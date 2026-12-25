// The ways to the PC other than Wi-Fi at home: the headset's USB network sharing screen, and the connections to a PC
// reached over the Internet. Called from native code (src/links.cpp).
// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.imryuma.newlink;

import android.app.Activity;
import android.content.Intent;
import android.util.Log;
import java.io.Closeable;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.util.Collections;
import java.util.HashSet;
import java.util.Set;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.TrustManager;
import javax.net.ssl.X509TrustManager;

public final class Links {
  private static final String TAG = "NewLink";

  // Android's own "USB tethering" screen: with a cable to the PC and the switch on, Windows sees a network adapter
  // (its built-in driver) and NewLink finds the PC there as on Wi-Fi. No developer mode. Apps cannot flip the switch.
  static boolean usbSharing(Activity activity, boolean open) {
    Intent i = new Intent().setClassName("com.android.settings", "com.android.settings.Settings$TetherSettingsActivity");
    if (activity.getPackageManager().resolveActivity(i, 0) == null) return false;
    if (open) {
      try {
        activity.startActivity(i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
      } catch (RuntimeException e) {
        Log.e(TAG, "links: USB sharing screen: " + e);
        return false;
      }
    }
    return true;
  }

  private static Links current;

  /** Keeps connections open to the PC's src/service/remote-link.js (the protocol is described there), until stopRemote. */
  static synchronized void startRemote(String host, int port, byte[] headsetId, byte[] key, byte[] fingerprint) {
    stopRemote();
    current = new Links(host, port, headsetId, key, fingerprint);
    for (int channel = 0; channel < PORTS.length; channel++) current.spawn(channel);
  }

  static synchronized void stopRemote() {
    if (current != null) current.close();
    current = null;
  }

  private static RemoteCall call;

  /** Calls a PC at an address the user typed (RemoteCall.java); null: stops. */
  static synchronized void startCall(String host, int port, byte[] headsetId, String name, byte[] paired) {
    if (call != null) call.close();
    call = host == null ? null : new RemoteCall(host, port, headsetId, name, paired);
    if (call != null) call.start();
  }

  static synchronized String callState() { return call == null ? "" : call.state; }

  private static final int[] PORTS = {9945, 9947};   // nl_control.h kControlPort, nl_protocol.h kTcpPort
  private final String host;
  private final int port;
  private final byte[] id, key, fingerprint;
  private final Set<Closeable> open = Collections.synchronizedSet(new HashSet<Closeable>());
  private volatile boolean running = true;

  private Links(String host, int port, byte[] id, byte[] key, byte[] fingerprint) {
    this.host = host;
    this.port = port;
    this.id = id;
    this.key = key;
    this.fingerprint = fingerprint;
  }

  private void close() {
    running = false;
    final Closeable[] all;
    synchronized (open) { all = open.toArray(new Closeable[0]); }
    // Closing a TLS socket writes to it: not on the caller's thread.
    new Thread(() -> { for (Closeable c : all) quietly(c); }, "nl-remote-close").start();
  }

  private void quietly(Closeable c) {
    open.remove(c);
    try { c.close(); } catch (IOException e) { /* already gone */ }
  }

  private void spawn(final int channel) {
    new Thread(() -> {
      while (running) {
        try {
          if (serve(channel)) continue;
        } catch (Exception e) {
          if (running) Log.i(TAG, "links: remote PC: " + e);
        }
        try { Thread.sleep(3000); } catch (InterruptedException e) { return; }
      }
    }, "nl-remote-" + channel).start();
  }

  /** One connection: waits until the PC wants it, hands it to this app's own listening port. False: try again later. */
  private boolean serve(int channel) throws Exception {
    final SSLSocket far = connect();
    boolean handed = false;
    try {
      DataInputStream in = new DataInputStream(far.getInputStream());
      OutputStream out = far.getOutputStream();
      byte[] pcNonce = new byte[16], nonce = new byte[16], proof = new byte[32];
      in.readFully(pcNonce);
      new SecureRandom().nextBytes(nonce);
      byte[] ch = {(byte) channel};
      byte[] k = RemoteCall.hmac(key, "nlc-remote".getBytes("US-ASCII"), fingerprint);
      byte[] hello = new byte[65];
      hello[0] = ch[0];
      System.arraycopy(id, 0, hello, 1, 16);
      System.arraycopy(nonce, 0, hello, 17, 16);
      System.arraycopy(RemoteCall.hmac(k, "hs".getBytes("US-ASCII"), pcNonce, nonce, ch), 0, hello, 33, 32);
      out.write(hello);
      in.readFully(proof);
      if (!MessageDigest.isEqual(proof, RemoteCall.hmac(k, "pc".getBytes("US-ASCII"), pcNonce, nonce))) throw new IOException("the PC failed the pairing check");
      Log.i(TAG, "links: remote PC reached, channel " + channel);
      far.setSoTimeout(40000);   // the PC sends a byte every 15 s while the connection waits
      int b;
      do b = in.read(); while (b == 0);
      if (b != 1) return false;
      far.setSoTimeout(0);
      final Socket near = new Socket();
      open.add(near);
      if (!running) { quietly(near); return false; }
      near.connect(new InetSocketAddress("127.0.0.1", PORTS[channel]), 2000);
      near.setTcpNoDelay(true);
      handed = true;
      pump(near, far.getOutputStream(), near.getInputStream(), far);
      pump(near, near.getOutputStream(), in, far);
      return true;   // the next connection waits already: the PC reconnects when it wants
    } finally {
      if (!handed) quietly(far);
    }
  }

  private void pump(final Socket near, final OutputStream to, final InputStream from, final SSLSocket far) {
    Thread t = new Thread(() -> {
      byte[] buf = new byte[65536];
      try {
        for (int n; (n = from.read(buf)) > 0; ) to.write(buf, 0, n);
      } catch (IOException e) { /* one side left */ }
      quietly(near);
      quietly(far);
    }, "nl-remote-pump");
    t.setPriority(Thread.MAX_PRIORITY);
    t.start();
  }

  private SSLSocket connect() throws Exception {
    // The PC's certificate is its own (no authority signs a home PC): the one it named over the paired connection.
    TrustManager pinned = new X509TrustManager() {
      public void checkClientTrusted(X509Certificate[] c, String type) throws CertificateException { throw new CertificateException(); }
      public void checkServerTrusted(X509Certificate[] c, String type) throws CertificateException {
        try {
          if (MessageDigest.isEqual(fingerprint, MessageDigest.getInstance("SHA-256").digest(c[0].getEncoded()))) return;
        } catch (java.security.NoSuchAlgorithmException e) { /* refused below */ }
        throw new CertificateException("not the paired PC's certificate");
      }
      public X509Certificate[] getAcceptedIssuers() { return new X509Certificate[0]; }
    };
    SSLContext tls = SSLContext.getInstance("TLS");
    tls.init(null, new TrustManager[] {pinned}, null);
    Socket plain = new Socket();
    open.add(plain);
    try {
      if (!running) throw new IOException("stopped");
      plain.connect(new InetSocketAddress(host, port), 8000);
      plain.setTcpNoDelay(true);
      plain.setSoTimeout(10000);
      SSLSocket s = (SSLSocket) tls.getSocketFactory().createSocket(plain, host, port, true);
      open.add(s);
      s.startHandshake();
      open.remove(plain);
      return s;
    } catch (Exception e) {
      quietly(plain);
      throw e;
    }
  }
}
