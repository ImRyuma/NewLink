"use strict";
// Remote connection: a paired headset away from home reaches this PC over the Internet. Off unless the user turns it on.
//
// At home every connection goes from the PC to the headset; away, the headset sits behind another router and must call.
// It opens TLS connections to this PC (java/.../Links.java), which wait here until something on the PC wants to talk to
// the headset: the control channel (headset-control.js) and the SteamVR driver connect to LOCAL_HOST on their usual
// ports, as if it were the headset, and each gets one waiting connection. Neither they nor the protocol know of it.
//
// Inside TLS, before anything else, both sides prove they hold the pairing key (stream/src/nl_auth.h), bound to the
// certificate they see so that nobody can sit in between:
//   PC      -> 16 bytes nonce
//   headset -> [u8 channel: 0 control, 1 stream, 2 only checks the pairing] [16 headset id] [16 nonce] [32 HMAC(k, "hs" pcNonce hsNonce channel)]
//   PC      -> [32 HMAC(k, "pc" pcNonce hsNonce)], then a WAIT byte now and then, then GO and the connection's own data
//   k = HMAC(pairing key, "nlc-remote" SHA-256(certificate))
// Channel 3 is a headset that is not paired yet: remote-pairing.js.
const tls = require("tls");
const net = require("net");
const fs = require("fs");
const path = require("path");
const crypto = require("crypto");
const os = require("os");
const upnp = require("./upnp.js");
const { RemotePairing } = require("./remote-pairing.js");

const REMOTE_PORT = 9949;
const LOCAL_HOST = "127.77.0.1";      // loopback, out of the way of other programs' 127.0.0.1
const CHANNEL_PORTS = [9945, 9947];   // nl_control.h kControlPort, nl_protocol.h kTcpPort
const WAIT = Buffer.from([0]), GO = Buffer.from([1]);
const MAX_UNPROVEN = 16, MAX_WAITING = 2;

const hmac = (key, ...parts) => { const h = crypto.createHmac("sha256", key); for (const p of parts) h.update(p); return h.digest(); };

// ---- self-signed certificate (Node has no call for it): the few DER structures of X.509 it needs
function der(tag, ...parts) {
  const body = Buffer.concat(parts);
  const n = body.length;
  return Buffer.concat([Buffer.from(n < 128 ? [tag, n] : n < 256 ? [tag, 0x81, n] : [tag, 0x82, n >> 8, n & 255]), body]);
}
function makeCertificate() {
  const { privateKey, publicKey } = crypto.generateKeyPairSync("ec", { namedCurve: "prime256v1" });
  const seq = (...p) => der(0x30, ...p);
  const ecdsaSha256 = seq(Buffer.from("06082a8648ce3d040302", "hex"));
  const name = seq(der(0x31, seq(Buffer.from("0603550403", "hex"), der(0x0c, Buffer.from("NewLink")))));
  const serial = crypto.randomBytes(8);
  serial[0] = (serial[0] & 0x7f) | 0x40;   // positive, no leading zero
  const tbs = seq(der(0xa0, der(0x02, Buffer.from([2]))), der(0x02, serial), ecdsaSha256, name,
    seq(der(0x17, Buffer.from("260101000000Z")), der(0x17, Buffer.from("491231235959Z"))), name,
    publicKey.export({ type: "spki", format: "der" }));
  const cert = seq(tbs, ecdsaSha256, der(0x03, Buffer.from([0]), crypto.sign("sha256", tbs, privateKey)));
  return { cert: "-----BEGIN CERTIFICATE-----\n" + cert.toString("base64").replace(/(.{64})/g, "$1\n").trim() + "\n-----END CERTIFICATE-----\n",
    key: privateKey.export({ type: "pkcs8", format: "pem" }) };
}
/** This PC's certificate, made once: headsets remember its fingerprint. */
function loadCertificate(file) {
  try {
    const c = JSON.parse(fs.readFileSync(file, "utf8"));
    new crypto.X509Certificate(c.cert); crypto.createPrivateKey(c.key);
    return c;
  } catch (_) { /* first use */ }
  const c = makeCertificate();
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, JSON.stringify(c), { mode: 0o600 });
  return c;
}

/** Whether a caller is on a local network (not 100.64/10, an operator's or a VPN's, nor this PC itself). */
function isNear(address) {
  const ip = String(address).replace(/^::ffff:/, "");
  return net.isIPv4(ip) && upnp.isPrivate(ip) && !/^(100|127)\./.test(ip);
}
/** This PC's address on a connection it shares (Windows' ICS always takes this one), or null. */
function sharedAddress(ifaces = os.networkInterfaces()) {
  const a = Object.values(ifaces).flat().find((x) => x && x.address === "192.168.137.1");
  return a ? a.address : null;
}

class RemoteLink {
  /**
   * o.pairing: the paired headsets; o.control: HeadsetControl; o.certFile; o.host: the address headsets call (a name the
   * user gave; else the router's, found with UPnP); o.name: this PC's; o.log(entry); o.onChange(status);
   * o.onPairing({name, headsetId, state, tries, internet}): as HeadsetControl's "pairing"; o.lan: only for headsets of
   * the local network, whose user types this address (a connection shared by Windows, see sharedAddress). Tests: o.port, o.localHost,
   * o.channelPorts, o.upnp.
   */
  constructor(o) {
    this.o = Object.assign({ port: REMOTE_PORT, localHost: LOCAL_HOST, channelPorts: CHANNEL_PORTS, upnp, log: () => {}, onChange: () => {}, onPairing: () => {}, name: "PC" }, o);
    this.invited = new RemotePairing({ pairing: this.o.pairing, name: this.o.name, log: this.o.log, emit: (p) => this.o.onPairing(p),
      busy: () => !!(this.o.control.pairingRequest && this.o.control.pairingRequest()) });
    this.waiting = [[], []];
    this.unproven = 0;
    this.servers = [];
    this.sockets = new Set();
    this.gateway = null;
    this.status = { state: "starting", address: "" };
  }

  async start() {
    const { cert, key } = loadCertificate(this.o.certFile);
    this.fingerprint = crypto.createHash("sha256").update(new crypto.X509Certificate(cert).raw).digest();
    const listen = (server, port, host) => new Promise((resolve, reject) => {
      server.once("error", reject);
      server.listen(port, host, () => { server.removeListener("error", reject); server.on("error", () => {}); resolve(); });
      this.servers.push(server);
    });
    const far = tls.createServer({ cert, key, minVersion: "TLSv1.2", handshakeTimeout: 10000 }, (s) => this.onHeadset(s));
    far.on("tlsClientError", (_e, s) => s.destroy());   // or silent connections stay, and fill the count below
    far.maxConnections = 32;
    try {
      for (const ch of [0, 1]) await listen(net.createServer((s) => this.onLocal(ch, s)), this.o.channelPorts[ch], this.o.localHost);
      await listen(far, this.o.port);
    } catch (e) {
      this.o.log({ kind: "remote-link", error: e.message });
      this.stop();
      this.setStatus("error");
      return;
    }
    if (this.stopped) return this.stop();
    this.timer = setInterval(() => this.tick(), 1000);
    if (this.o.lan) this.setStatus("lan", this.o.lan);
    else await this.publish();
  }

  /** The address headsets call, given to them over the control channel while they are at home. */
  async publish() {
    clearTimeout(this.renew);
    let state = "ok", address = this.o.host || "";
    if (!address) {
      try {
        const r = await this.o.upnp.openPort(this.o.port, this.gateway);
        this.gateway = r.gateway;
        address = r.address;
        if (this.o.upnp.isPrivate(address)) { state = "shared-address"; address = ""; }
      } catch (e) {
        this.o.log({ kind: "remote-link", upnp: e.message });
        this.gateway = null;
        state = "no-upnp";
      }
      if (this.stopped) return this.closeRouterPort();
      this.renew = setTimeout(() => this.publish(), (state === "no-upnp" ? 300 : this.o.upnp.LEASE_SEC / 2) * 1000);
      this.renew.unref();
    }
    this.o.control.setRemote(address ? { host: address, port: this.o.port, fingerprint: this.fingerprint } : null);
    this.setStatus(state, address);
  }

  setStatus(state, address = "") {
    if (this.status.state === state && this.status.address === address) return;
    this.status = { state, address };
    this.o.log({ kind: "remote-link", state });   // without the address: the log goes into reports
    this.o.onChange(this.status);
  }

  /** The code typed for the headset that asks to be paired over the Internet. False when none does. */
  enterCode(code) { return this.invited.enterCode(code); }

  closeRouterPort() {
    const gw = this.gateway;
    this.gateway = null;
    return gw ? this.o.upnp.closePort(this.o.port, gw).catch(() => {}) : Promise.resolve();
  }

  /** forget: the user turned remote access off, so the headsets forget the address too. */
  stop(forget = false) {
    this.stopped = true;
    clearInterval(this.timer);
    clearTimeout(this.renew);
    if (forget) this.o.control.setRemote({ host: "", port: 0, fingerprint: Buffer.alloc(32) });
    for (const s of this.servers) try { s.close(); } catch (_) { /* never listened */ }
    for (const s of this.sockets) s.destroy();
    return this.closeRouterPort();
  }

  track(s) {
    this.sockets.add(s);
    s.on("close", () => this.sockets.delete(s));
    s.on("error", () => {});
    s.setNoDelay(true);
  }

  onHeadset(s) {
    this.track(s);
    const near = isNear(s.remoteAddress);
    if (this.o.lan && !near) { s.destroy(); return; }
    if (this.unproven >= MAX_UNPROVEN) { s.destroy(); return; }
    this.unproven++;
    const nonce = crypto.randomBytes(16);
    const timer = setTimeout(() => s.destroy(), 10000);
    let buf = Buffer.alloc(0), counted = true;
    const settled = () => { if (counted) { counted = false; this.unproven--; clearTimeout(timer); } };
    s.on("close", settled);
    s.write(nonce);
    const onData = (d) => {
      buf = Buffer.concat([buf, d]);
      if (buf.length < 65) return;
      s.removeListener("data", onData);
      s.pause();
      settled();
      if (buf[0] === 3) {
        if (buf.length > 65 || !this.invited.start(s, this.fingerprint, nonce, buf)) s.destroy();
        return;
      }
      const channel = buf[0], id = buf.subarray(1, 17).toString("hex"), hsNonce = buf.subarray(17, 33);
      const key = this.o.pairing.get(id);
      const k = hmac(key || crypto.randomBytes(32), "nlc-remote", this.fingerprint);
      const good = crypto.timingSafeEqual(hmac(k, "hs", nonce, hsNonce, buf.subarray(0, 1)), buf.subarray(33, 65));
      if (!key || !good || channel > 2 || buf.length > 65) {
        this.o.log({ kind: "remote-link", refused: key ? "proof" : "unknown-headset" });
        s.destroy();
        return;
      }
      if (channel === 2) { s.end(hmac(k, "pc", nonce, hsNonce)); return; }
      s.write(hmac(k, "pc", nonce, hsNonce));
      s.setKeepAlive(true, 15000);
      const w = { s, id, near, lastSent: Date.now() };
      const list = this.waiting[channel];
      list.push(w);
      if (list.length > MAX_WAITING) list.shift().s.destroy();
      s.on("close", () => { const i = list.indexOf(w); if (i >= 0) list.splice(i, 1); });
      if (channel === 0) this.tick();
    };
    s.on("data", onData);
  }

  /** The control channel or the driver connects as if to the headset: it gets a waiting connection. */
  onLocal(channel, local) {
    this.track(local);
    const w = this.waiting[channel].shift();
    if (!w) { local.destroy(); return; }   // it tries again by itself
    w.s.write(GO);
    w.s.pipe(local);
    local.pipe(w.s);
    w.s.on("close", () => local.destroy());
    local.on("close", () => w.s.destroy());
  }

  tick() {
    const now = Date.now();
    for (const list of this.waiting)
      for (const w of list) if (now - w.lastSent > 15000) { w.lastSent = now; w.s.write(WAIT); }   // keeps the routers' tables
    const w = this.waiting[0][0];
    if (w && !this.o.control.peer) {
      const h = this.o.pairing.list().find((x) => x.id === w.id);
      this.o.control.connect({ address: this.o.localHost, port: this.o.channelPorts[0], headsetId: w.id, name: h ? h.name : "Headset", link: w.near ? null : "internet" });
    }
  }
}

module.exports = { RemoteLink, isNear, sharedAddress, loadCertificate, hmac, REMOTE_PORT, LOCAL_HOST };
