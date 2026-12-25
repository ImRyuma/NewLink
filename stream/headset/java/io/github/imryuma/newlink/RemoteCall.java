// Calls a PC at an address the user typed: finds which paired PC it is, or pairs with it over the Internet. The PC's
// side and the reasons for the exchange are in src/service/remote-link.js (channel 2) and remote-pairing.js (channel 3).
// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.imryuma.newlink;

import java.io.DataInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.OutputStream;
import java.math.BigInteger;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.util.Arrays;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.TrustManager;
import javax.net.ssl.X509TrustManager;

final class RemoteCall {
  private static final BigInteger P = new BigInteger(
      "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DD" +
      "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED" +
      "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F" +
      "83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B" +
      "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6955817183995497CEA956AE515D2261898FA0510" +
      "15728E5A8AACAA68FFFFFFFFFFFFFFFF", 16);
  private static final int SIZE = 256, TRIES = 3;

  /** For control.cpp: "calling", "code 123456", "wrong 123456", "unreachable", "refused", or
      "done <PC id> <key> <certificate hash> <PC name>" (hexadecimal; no name: a PC that was paired already). */
  volatile String state = "calling";

  private final String host, name;
  private final int port;
  private final byte[] id, paired;
  private final SecureRandom random = new SecureRandom();
  private Socket open;
  private boolean closed;
  private byte[] fingerprint;

  /** paired: the PCs this headset knows, 16 bytes of id and 32 of key each. */
  RemoteCall(String host, int port, byte[] headsetId, String name, byte[] paired) {
    this.host = host;
    this.port = port;
    this.id = headsetId;
    this.name = name;
    this.paired = paired;
  }

  void start() { new Thread(this::run, "nl-remote-call").start(); }

  void close() {
    final Socket s;
    synchronized (this) { closed = true; s = open; }
    if (s != null) new Thread(() -> quietly(s), "nl-remote-close").start();   // closing TLS writes: not on the caller's thread
  }

  void run() {
    try {
      for (int i = 0; i + 48 <= paired.length; i += 48) {
        byte[] pc = Arrays.copyOfRange(paired, i, i + 16), key = Arrays.copyOfRange(paired, i + 16, i + 48);
        if (knows(key)) { state = "done " + hex(pc) + " " + hex(key) + " " + hex(fingerprint) + " "; return; }
      }
      pair();
    } catch (Unreachable e) {
      state = "unreachable";
    } catch (Exception e) {
      state = "refused";
    }
  }

  private static final class Unreachable extends IOException {}

  /** Whether the PC there holds this key. */
  private boolean knows(byte[] key) throws Exception {
    try (SSLSocket s = connect()) {
      DataInputStream in = new DataInputStream(s.getInputStream());
      byte[] pcNonce = new byte[16], nonce = nonce(), hello = new byte[65], proof = new byte[32];
      in.readFully(pcNonce);
      byte[] k = hmac(key, ascii("nlc-remote"), fingerprint);
      hello[0] = 2;
      System.arraycopy(id, 0, hello, 1, 16);
      System.arraycopy(nonce, 0, hello, 17, 16);
      System.arraycopy(hmac(k, ascii("hs"), pcNonce, nonce, new byte[] {2}), 0, hello, 33, 32);
      s.getOutputStream().write(hello);
      in.readFully(proof);
      return MessageDigest.isEqual(proof, hmac(k, ascii("pc"), pcNonce, nonce));
    } catch (Unreachable e) {
      throw e;
    } catch (IOException e) {
      return false;   // it hung up: another PC's key
    }
  }

  private void pair() throws Exception {
    try (SSLSocket s = connect()) {
      DataInputStream in = new DataInputStream(s.getInputStream());
      OutputStream out = s.getOutputStream();
      byte[] pcNonce = new byte[16], hello = new byte[65], a = new byte[SIZE];
      in.readFully(pcNonce);
      hello[0] = 3;
      System.arraycopy(id, 0, hello, 1, 16);
      System.arraycopy(nonce(), 0, hello, 17, 16);
      byte[] n = name.getBytes("UTF-8");
      System.arraycopy(n, 0, hello, 33, Math.min(n.length, 31));
      out.write(hello);
      s.setSoTimeout(40000);   // the PC sends a byte every 15 s while its user looks for the code
      final String code = String.format(java.util.Locale.ROOT, "%06d", random.nextInt(1000000));
      int type = in.read();
      if (type != 0 && type != 2) throw new EOFException();   // no code is shown for a PC that hung up at once
      state = "code " + code;
      for (int tries = 0; tries < TRIES; tries++) {
        while (type == 0) type = in.read();
        if (type != 2) throw new EOFException();
        in.readFully(a);
        BigInteger theirs = new BigInteger(1, a), x = new BigInteger(256, random), g = generator(code, pcNonce, hello);
        if (theirs.compareTo(BigInteger.ONE) <= 0 || theirs.compareTo(P.subtract(BigInteger.ONE)) >= 0) throw new IOException();
        byte[] mine = bytes(g.modPow(x, P)), secret = bytes(theirs.modPow(x, P));
        byte[] t = sha(fingerprint, pcNonce, hello, a, mine);
        byte[] answer = Arrays.copyOf(mine, SIZE + 32);
        System.arraycopy(hmac(secret, ascii("hs"), t), 0, answer, SIZE, 32);
        out.write(answer);
        type = in.read();
        if (type == 3) {
          byte[] proof = new byte[32], pc = new byte[16], pcName = new byte[48];
          in.readFully(proof);
          in.readFully(pc);
          in.readFully(pcName);
          if (!MessageDigest.isEqual(proof, hmac(secret, ascii("pc"), t, pc, pcName))) throw new IOException();
          int len = 0;
          while (len < pcName.length && pcName[len] != 0) len++;
          state = "done " + hex(pc) + " " + hex(hmac(secret, ascii("key"), t)) + " " + hex(fingerprint) + " " +
              (len > 0 ? new String(pcName, 0, len, "UTF-8") : "PC");
          return;
        }
        if (type != 4) throw new EOFException();
        state = "wrong " + code;
        type = 0;
      }
      throw new IOException();
    }
  }

  private BigInteger generator(String code, byte[] pcNonce, byte[] hello) throws Exception {
    byte[] wide = new byte[9 * 32];
    for (int i = 0; i < 9; i++)
      System.arraycopy(sha(ascii("nlc-remote-code" + code), fingerprint, pcNonce, hello, new byte[] {(byte) i}), 0, wide, i * 32, 32);
    return new BigInteger(1, wide).modPow(BigInteger.valueOf(2), P);
  }

  private SSLSocket connect() throws Exception {
    // Any certificate: its hash enters the proofs above, which only the PC that holds it can answer.
    TrustManager any = new X509TrustManager() {
      public void checkClientTrusted(X509Certificate[] c, String type) throws CertificateException { throw new CertificateException(); }
      public void checkServerTrusted(X509Certificate[] c, String type) throws CertificateException {
        try { fingerprint = sha(c[0].getEncoded()); } catch (Exception e) { throw new CertificateException(e); }
      }
      public X509Certificate[] getAcceptedIssuers() { return new X509Certificate[0]; }
    };
    SSLContext tls = SSLContext.getInstance("TLS");
    tls.init(null, new TrustManager[] {any}, null);
    Socket plain = new Socket();
    hold(plain);
    try {
      plain.connect(new InetSocketAddress(host, port), 8000);
    } catch (IOException e) {
      quietly(plain);
      throw new Unreachable();
    }
    try {
      plain.setSoTimeout(10000);
      SSLSocket s = (SSLSocket) tls.getSocketFactory().createSocket(plain, host, port, true);
      s.startHandshake();
      hold(s);
      return s;
    } catch (IOException e) {
      quietly(plain);
      throw e;
    }
  }

  private synchronized void hold(Socket s) throws IOException {
    if (closed) { quietly(s); throw new IOException("closed"); }
    open = s;
  }

  private byte[] nonce() {
    byte[] b = new byte[16];
    random.nextBytes(b);
    return b;
  }

  private static void quietly(Socket s) {
    try { s.close(); } catch (IOException e) { /* already gone */ }
  }

  private static byte[] ascii(String s) throws IOException { return s.getBytes("US-ASCII"); }

  private static byte[] bytes(BigInteger v) {   // SIZE bytes, big-endian
    byte[] b = v.toByteArray(), out = new byte[SIZE];
    int n = Math.min(b.length, SIZE);
    System.arraycopy(b, b.length - n, out, SIZE - n, n);
    return out;
  }

  private static String hex(byte[] b) {
    StringBuilder s = new StringBuilder();
    for (byte x : b) s.append(String.format("%02x", x));
    return s.toString();
  }

  private static byte[] sha(byte[]... parts) throws Exception {
    MessageDigest d = MessageDigest.getInstance("SHA-256");
    for (byte[] p : parts) d.update(p);
    return d.digest();
  }

  static byte[] hmac(byte[] key, byte[]... parts) throws Exception {
    Mac m = Mac.getInstance("HmacSHA256");
    m.init(new SecretKeySpec(key, "HmacSHA256"));
    for (byte[] p : parts) m.update(p);
    return m.doFinal();
  }
}
