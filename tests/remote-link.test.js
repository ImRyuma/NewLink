"use strict";
const assert = require("assert");
const crypto = require("crypto");
const fs = require("fs");
const net = require("net");
const os = require("os");
const path = require("path");
const tls = require("tls");
const { RemoteLink, isNear, sharedAddress, loadCertificate, hmac } = require("../src/service/remote-link");
const { exchange, sha, mac } = require("../src/service/remote-pairing");
const { MemoryPairing } = require("../src/service/headset-pairing");
const { script } = require("../src/service/firewall");
const { parseGateway, isPrivate } = require("../src/service/upnp");

const ID = "00112233445566778899aabbccddeeff";
const freePort = () => new Promise((r) => { const s = net.createServer().listen(0, "127.0.0.1", () => { const p = s.address().port; s.close(() => r(p)); }); });
const until = async (f) => { for (let i = 0; i < 200 && !f(); i++) await new Promise((r) => setTimeout(r, 20)); assert.ok(f(), "timed out: " + f); };

/** What Links.java does: one proven connection for `channel`. Resolves {socket, first: what came after the proof} or null when refused. */
function headset(port, key, channel, tamper, host = "127.0.0.1") {
  return new Promise((resolve) => {
    const s = tls.connect({ port, host, rejectUnauthorized: false });
    let buf = Buffer.alloc(0), k, nonce, mine;
    s.on("error", () => {});
    s.on("close", () => resolve(null));
    s.on("data", function onData(d) {
      buf = Buffer.concat([buf, d]);
      if (!nonce && buf.length >= 16) {
        nonce = buf.subarray(0, 16); buf = buf.subarray(16);
        const fp = crypto.createHash("sha256").update(s.getPeerCertificate().raw).digest();
        if (tamper) fp[0] ^= 1;   // a certificate that is not the PC's
        k = hmac(key, "nlc-remote", fp);
        mine = crypto.randomBytes(16);
        const ch = Buffer.from([channel]);
        s.write(Buffer.concat([ch, Buffer.from(ID, "hex"), mine, hmac(k, "hs", nonce, mine, ch)]));
      }
      if (nonce && buf.length >= 32) {
        s.removeListener("data", onData);
        assert.ok(buf.subarray(0, 32).equals(hmac(k, "pc", nonce, mine)), "the PC's own proof");
        resolve({ socket: s, first: buf.subarray(32) });
      }
    });
  });
}

/** What RemoteCall.java does to be paired with the code its headset shows. Resolves the key, or null when refused. */
function unpairedHeadset(port, code, fakeCertificate) {
  return new Promise((resolve) => {
    const s = tls.connect({ port, host: "127.0.0.1", rejectUnauthorized: false });
    const hello = Buffer.concat([Buffer.from([3]), Buffer.from(ID, "hex"), crypto.randomBytes(16), Buffer.alloc(32)]);
    hello.write("Quest 3", 33);
    let buf = Buffer.alloc(0), fp, nonce, S, T;
    s.on("error", () => {});
    s.on("close", () => resolve(null));
    s.on("data", (d) => {
      buf = Buffer.concat([buf, d]);
      if (!nonce && buf.length >= 16) {
        nonce = buf.subarray(0, 16); buf = buf.subarray(16);
        fp = sha(s.getPeerCertificate().raw);
        if (fakeCertificate) fp[0] ^= 1;
        s.write(hello);
      }
      while (buf.length && (buf[0] === 0 || buf[0] === 4)) buf = buf.subarray(1);
      if (buf[0] === 2 && buf.length >= 257) {
        const theirs = buf.subarray(1, 257), dh = exchange(code, fp, nonce, hello);
        buf = buf.subarray(257);
        S = dh.secret(theirs); T = sha(fp, nonce, hello, theirs, dh.mine);
        s.write(Buffer.concat([dh.mine, mac(S, "hs", T)]));
      }
      if (buf[0] === 3 && buf.length >= 97) {
        assert.ok(buf.subarray(1, 33).equals(mac(S, "pc", T, buf.subarray(33, 97))), "the PC's proof");
        resolve({ key: mac(S, "key", T), pcId: buf.subarray(33, 49), name: buf.subarray(49, 97).toString().replace(/\0.*$/s, "") });
      }
    });
  });
}

module.exports = [
  ["pairs a headset over the Internet with the code it shows, and only with it", async () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "newlink-remote-"));
    const pairing = new MemoryPairing(Buffer.alloc(16, 1)), states = [];
    const ports = [await freePort(), await freePort(), await freePort()];
    const link = new RemoteLink({ pairing, certFile: path.join(dir, "cert.json"), port: ports[2], localHost: "127.0.0.1", channelPorts: ports.slice(0, 2),
      host: "home.example", name: "PC-1", onPairing: (p) => states.push(p), control: { peer: null, setRemote() {} } });
    await link.start();
    const last = (state) => until(() => states.length && states[states.length - 1].state === state);
    try {
      assert.strictEqual(link.enterCode("123456"), false, "nobody asks");
      const asked = unpairedHeadset(ports[2], "123456");
      await last("code");
      assert.deepStrictEqual(states[0], { name: "Quest 3", headsetId: ID, state: "code", tries: 3, internet: true });
      assert.strictEqual(await unpairedHeadset(ports[2], "123456"), null, "one at a time");
      assert.strictEqual(link.enterCode("12345"), false);
      assert.ok(link.enterCode("654321"));
      await last("wrong");
      assert.strictEqual(pairing.get(ID), null);
      assert.ok(link.enterCode("123 456"));
      const r = await asked;
      await last("paired");
      assert.ok(r.key.equals(pairing.get(ID)) && r.pcId.equals(pairing.pcId));
      assert.strictEqual(r.name, "PC-1");
      const check = await headset(ports[2], r.key, 2);
      assert.ok(check, "known from now on");
      check.socket.destroy();
      pairing.remove(ID);
      // Three wrong codes, then someone in between who shows his own certificate: never paired.
      const wrong = unpairedHeadset(ports[2], "111111");
      await last("code");
      for (const next of ["wrong", "wrong", "ended"]) {
        const n = states.length;
        assert.ok(link.enterCode("222222"));
        await until(() => states.length > n);
        assert.strictEqual(states[n].state, next);
      }
      assert.strictEqual(await wrong, null);
      unpairedHeadset(ports[2], "123456", true);
      await last("code");
      assert.ok(link.enterCode("123456"));
      await last("wrong");
      assert.strictEqual(pairing.get(ID), null);
    } finally { await link.stop(); }
  }],
  ["carries a remote headset's connections, for a paired headset only", async () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "newlink-remote-"));
    const pairing = new MemoryPairing(Buffer.alloc(16, 1)), key = crypto.randomBytes(32);
    pairing.add(ID, "PICO 4 Pro", key);
    const ports = [await freePort(), await freePort(), await freePort()];
    const asked = [], told = [], closed = [];
    const link = new RemoteLink({ pairing, certFile: path.join(dir, "cert.json"), port: ports[2], localHost: "127.0.0.1", channelPorts: ports.slice(0, 2),
      control: { peer: null, connect(r) { asked.push(r); this.peer = r; }, setRemote: (r) => told.push(r) },
      upnp: { LEASE_SEC: 3600, isPrivate, openPort: async () => ({ gateway: {}, address: "203.0.113.7" }), closePort: async (p) => closed.push(p) } });
    await link.start();
    try {
      assert.deepStrictEqual(link.status, { state: "ok", address: "203.0.113.7" });
      assert.strictEqual(told[0].host, "203.0.113.7");
      assert.strictEqual(await headset(ports[2], crypto.randomBytes(32), 0), null, "another key");
      assert.strictEqual(await headset(ports[2], key, 0, true), null, "someone in between");
      assert.strictEqual(asked.length, 0);
      const control = await headset(ports[2], key, 0);
      await until(() => asked.length === 1);
      assert.deepStrictEqual(asked[0], { address: "127.0.0.1", port: ports[0], headsetId: ID, name: "PICO 4 Pro", link: "internet" });
      control.socket.destroy();
      // The driver's connection: GO, then its bytes as they are, both ways.
      const stream = await headset(ports[2], key, 1);
      let got = stream.first, back = Buffer.alloc(0);
      stream.socket.on("data", (d) => { got = Buffer.concat([got, d]); });
      const local = net.connect(ports[1], "127.0.0.1");
      local.on("data", (d) => { back = Buffer.concat([back, d]); });
      const video = crypto.randomBytes(300000);
      local.write(video);
      stream.socket.write("tracking");
      await until(() => got.length === video.length + 1 && back.length === 8);
      assert.strictEqual(got[0], 1);
      assert.ok(got.subarray(1).equals(video));
      local.destroy();
      await until(() => stream.socket.destroyed);
    } finally { await link.stop(true); }
    assert.strictEqual(told[told.length - 1].port, 0, "turned off: the headset forgets the address");
    assert.deepStrictEqual(closed, [ports[2]]);
  }],
  ["on a connection shared by Windows, only headsets of the local network may call, as if they were on its Wi-Fi", async () => {
    const at = (address) => ({ a: [{ address, family: "IPv4" }], b: undefined });
    assert.strictEqual(sharedAddress(at("192.168.137.1")), "192.168.137.1");
    assert.strictEqual(sharedAddress(at("192.168.1.20")), null);
    for (const ip of ["192.168.137.40", "::ffff:10.0.0.4", "172.20.0.9"]) assert.ok(isNear(ip), ip);
    for (const ip of ["203.0.113.7", "::ffff:8.8.8.8", "100.70.1.1", "127.0.0.1", "2001:db8::1", undefined]) assert.ok(!isNear(ip), String(ip));
    const pairing = new MemoryPairing(Buffer.alloc(16, 1)), key = crypto.randomBytes(32), asked = [];
    pairing.add(ID, "VIVE XR Elite", key);
    const ports = [await freePort(), await freePort(), await freePort()];
    const link = new RemoteLink({ pairing, lan: "192.168.137.1", certFile: path.join(fs.mkdtempSync(path.join(os.tmpdir(), "newlink-lan-")), "cert.json"),
      port: ports[2], localHost: "127.0.0.1", channelPorts: ports.slice(0, 2),
      control: { peer: null, connect(r) { asked.push(r); this.peer = r; }, setRemote: () => assert.fail("no Internet address to give") },
      upnp: { openPort: () => assert.fail("no port to open on a router") } });
    await link.start();
    try {
      assert.deepStrictEqual(link.status, { state: "lan", address: "192.168.137.1" });
      assert.strictEqual(await headset(ports[2], key, 0), null, "not from a local network");
      const own = Object.values(os.networkInterfaces()).flat().find((x) => isNear(x.address));
      if (!own) return;
      const h = await headset(ports[2], key, 0, false, own.address);
      await until(() => asked.length === 1);
      assert.strictEqual(asked[0].link, null);
      h.socket.destroy();
    } finally { await link.stop(); }
  }],
  ["the firewall rule names this program only, whatever its path", () => {
    const s = script("C:\\Users\\O'Neil\\NewLink.exe", 9949);
    assert.ok(s.includes("$exe = 'C:\\Users\\O''Neil\\NewLink.exe'") && s.includes("-LocalPort 9949"));
  }],
  ["keeps the same certificate from one start to the next", () => {
    const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), "newlink-cert-")), "cert.json");
    const a = loadCertificate(file);
    assert.deepStrictEqual(loadCertificate(file), a);
    const x = new crypto.X509Certificate(a.cert);
    assert.ok(x.verify(x.publicKey) && x.checkPrivateKey(crypto.createPrivateKey(a.key)));
  }],
  ["reads the router's description and its address", () => {
    const xml = "<root><service><serviceType>urn:schemas-upnp-org:service:Layer3Forwarding:1</serviceType><controlURL>/l3</controlURL></service>" +
      "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType><controlURL>/ctl/IP</controlURL></service></root>";
    assert.deepStrictEqual(parseGateway(xml, "http://192.168.1.1:5000/d.xml"), { type: "urn:schemas-upnp-org:service:WANIPConnection:1", url: "http://192.168.1.1:5000/ctl/IP" });
    assert.strictEqual(parseGateway(xml.replace("/ctl/IP", "http://203.0.113.9/x"), "http://192.168.1.1:5000/d.xml"), null, "another host");
    assert.strictEqual(parseGateway("<root/>", "http://192.168.1.1/"), null);
    for (const ip of ["", "10.1.2.3", "192.168.1.1", "172.20.0.1", "100.70.1.1", "0.0.0.0"]) assert.ok(isPrivate(ip), ip);
    for (const ip of ["203.0.113.7", "100.128.0.1", "172.32.0.1"]) assert.ok(!isPrivate(ip), ip);
  }],
];
