"use strict";
// Pairing a headset that calls over the Internet (remote-link.js, channel 3). The headset shows a 6-digit code, its
// user reads it to the person at this PC, who types it: both sides then share a pairing key, as at home.
//
// Nothing vouches for the certificate yet, so the code must do it, against someone in between who could try the million
// codes on whatever he records. Hence a Diffie-Hellman exchange whose generator comes from the code and the certificate
// (SPEKE, in the 2048-bit group of RFC 3526): a wrong code or another certificate gives unrelated secrets, and each
// exchange tests one code only. The headset's side is java/.../RemoteCall.java. After the headset's 65 bytes
// ([3] [16 headset id] [16 nonce] [32 name]) and the PC's 16-byte nonce:
//   PC      -> [0] now and then while the code is awaited; [2] [256 A] for each code typed
//   headset -> [256 B] [32 HMAC(S, "hs" T)]
//   PC      -> [4]: wrong code; or [3] [32 HMAC(S, "pc" T pcId name)] [16 PC id] [48 PC name]
//   g = (SHA-256(seed 0) .. SHA-256(seed 8) mod p)^2, seed = "nlc-remote-code" code certificate-hash pcNonce hello
//   S = g^(ab), T = SHA-256(certificate-hash pcNonce hello A B), pairing key = HMAC(S, "key" T)
const crypto = require("crypto");

const P = BigInt("0x" +
  "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DD" +
  "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED" +
  "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F" +
  "83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B" +
  "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6955817183995497CEA956AE515D2261898FA0510" +
  "15728E5A8AACAA68FFFFFFFFFFFFFFFF");
const SIZE = 256, TRIES = 3, NAME = 48;

const sha = (...parts) => { const h = crypto.createHash("sha256"); for (const p of parts) h.update(p); return h.digest(); };
const mac = (key, ...parts) => { const h = crypto.createHmac("sha256", key); for (const p of parts) h.update(p); return h.digest(); };
const toInt = (b) => BigInt("0x" + b.toString("hex"));
const toBytes = (n) => Buffer.from(n.toString(16).padStart(SIZE * 2, "0"), "hex");
function power(base, e) {
  let r = 1n;
  for (base %= P; e > 0n; e >>= 1n) { if (e & 1n) r = r * base % P; base = base * base % P; }
  return r;
}
/** One side of the exchange: {mine: bytes to send, secret(theirs): S, or null when theirs is not a usable value}. */
function exchange(code, fingerprint, pcNonce, hello) {
  const seed = [Buffer.from("nlc-remote-code" + code), fingerprint, pcNonce, hello];
  const g = power(toInt(Buffer.concat(Array.from({ length: 9 }, (_, i) => sha(...seed, Buffer.from([i]))))), 2n);
  const x = toInt(crypto.randomBytes(32));
  return { mine: toBytes(power(g, x)), secret(theirs) {
    const v = toInt(theirs);
    return v > 1n && v < P - 1n ? toBytes(power(v, x)) : null;
  } };
}

class RemotePairing {
  /** o.pairing: PairingStore; o.name: this PC's; o.busy(): another headset is being paired; o.emit(state); o.log(entry). */
  constructor(o) { this.o = o; this.now = null; }

  /** Takes the connection of a headset that asks to be paired. False: not now. */
  start(socket, fingerprint, pcNonce, hello) {
    if (this.now || this.o.busy()) return false;
    const name = hello.subarray(33, 65).toString("utf8").replace(/\0[\s\S]*$/, "").replace(/[\x00-\x1f\ufffd]/g, "").trim() || "Headset";
    const p = this.now = { socket, fingerprint, pcNonce, hello: Buffer.from(hello), headsetId: hello.subarray(1, 17).toString("hex"), name, tries: TRIES, dh: null, buf: Buffer.alloc(0) };
    const alive = setInterval(() => socket.write(Buffer.from([0])), 15000);
    const limit = setTimeout(() => socket.destroy(), 300000);
    socket.on("data", (d) => this.onData(p, d));
    socket.on("close", () => {
      clearInterval(alive); clearTimeout(limit);
      this.now = null;
      if (!p.done) this.tell(p, "ended");
    });
    socket.resume();
    this.tell(p, "code");
    return true;
  }

  tell(p, state) { this.o.emit({ name: p.name, headsetId: p.headsetId, state, tries: p.tries, internet: true }); }

  /** The code typed on this PC. False when no headset waits for one, or when it is malformed. */
  enterCode(code) {
    const p = this.now;
    code = String(code || "").replace(/\s+/g, "");
    if (!p || p.dh || p.done || p.socket.destroyed || !/^\d{6}$/.test(code)) return false;
    p.dh = exchange(code, p.fingerprint, p.pcNonce, p.hello);
    p.socket.write(Buffer.concat([Buffer.from([2]), p.dh.mine]));
    return true;
  }

  onData(p, d) {
    if (!p.dh) { p.socket.destroy(); return; }   // it only ever answers
    p.buf = Buffer.concat([p.buf, d]);
    if (p.buf.length < SIZE + 32) return;
    const theirs = p.buf.subarray(0, SIZE), proof = p.buf.subarray(SIZE, SIZE + 32), S = p.dh.secret(theirs);
    const T = sha(p.fingerprint, p.pcNonce, p.hello, p.dh.mine, theirs);
    const good = !!S && p.buf.length === SIZE + 32 && crypto.timingSafeEqual(mac(S, "hs", T), proof);
    p.dh = null;
    p.buf = Buffer.alloc(0);
    if (!good) {
      p.tries--;
      this.o.log({ kind: "remote-link", pairing: "wrong-code" });
      p.socket.write(Buffer.from([4]));
      if (p.tries > 0) this.tell(p, "wrong"); else p.socket.end();
      return;
    }
    try { this.o.pairing.add(p.headsetId, p.name, mac(S, "key", T)); }
    catch (e) { this.o.log({ kind: "error", where: "remotePairing", message: e.message }); p.socket.destroy(); return; }
    p.done = true;
    const name = Buffer.alloc(NAME);
    name.write(this.o.name, 0, NAME - 1, "utf8");
    p.socket.end(Buffer.concat([Buffer.from([3]), mac(S, "pc", T, this.o.pairing.pcId, name), this.o.pairing.pcId, name]));
    this.o.log({ kind: "remote-link", pairing: "paired" });
    this.tell(p, "paired");
  }
}

module.exports = { RemotePairing, exchange, sha, mac };
