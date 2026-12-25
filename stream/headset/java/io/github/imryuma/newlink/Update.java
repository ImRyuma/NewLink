// Installs a newer version of this app, received from the paired PC and checked against its SHA-256 (src/control.cpp),
// with Android's own installer, which asks the user to confirm. Called from native code (src/links.cpp).
// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.imryuma.newlink;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;

/** The manifest's receiver, not exported: hears what the installer says of the session. */
public final class Update extends BroadcastReceiver {
  private static final String TAG = "NewLink";
  // control.h, UpdateState
  private static final int INSTALLING = 4, FAILED = 6, REFUSED = 7, OTHER_KEY = 8;

  private static volatile int state = FAILED;
  private static volatile int session = -1;

  static int state() { return state; }

  /** Whether the user lets this app install apps; opens Android's setting for it otherwise. */
  static boolean allowed(Activity activity) {
    if (activity.getPackageManager().canRequestPackageInstalls()) return true;
    try {
      activity.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:" + activity.getPackageName()))
          .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
    } catch (RuntimeException e) {   // no such screen on this headset: the panel's text says what else to do
      Log.e(TAG, "update: no setting for unknown apps: " + e);
    }
    return false;
  }

  static void install(Activity activity, String path) {
    final Context app = activity.getApplicationContext();
    state = INSTALLING;
    new Thread(() -> {
      File apk = new File(path);
      try {
        int problem = check(app.getPackageManager(), app.getPackageName(), path);
        if (problem == 0) commit(app, apk);
        else state = problem;
      } catch (Exception e) {
        Log.e(TAG, "update: " + e);
        state = FAILED;
      } finally {
        apk.delete();   // the installer has its own copy
      }
    }, "nl-update").start();
  }

  /** 0 when the APK is a newer version of this very app; Android checks the same later, with a less clear message. */
  @SuppressWarnings("deprecation")
  private static int check(PackageManager pm, String self, String path) throws PackageManager.NameNotFoundException {
    // GET_SIGNATURES: with GET_SIGNING_CERTIFICATES alone, Android 10 (PICO 4) leaves out an archive's certificates.
    PackageInfo now = pm.getPackageInfo(self, PackageManager.GET_SIGNATURES);
    PackageInfo next = pm.getPackageArchiveInfo(path, PackageManager.GET_SIGNATURES);
    if (next == null || next.signatures == null || !self.equals(next.packageName) || next.getLongVersionCode() <= now.getLongVersionCode()) {
      Log.e(TAG, "update: not a newer version of this app");
      return FAILED;
    }
    return Arrays.equals(now.signatures, next.signatures) ? 0 : OTHER_KEY;
  }

  private static synchronized void commit(Context app, File apk) throws IOException {
    PackageInstaller installer = app.getPackageManager().getPackageInstaller();
    for (PackageInstaller.SessionInfo old : installer.getMySessions()) {   // never confirmed
      try { installer.abandonSession(old.getSessionId()); } catch (RuntimeException e) { /* over already */ }
    }
    PackageInstaller.SessionParams params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
    params.setAppPackageName(app.getPackageName());
    params.setSize(apk.length());
    int id = installer.createSession(params);
    session = id;
    try (PackageInstaller.Session s = installer.openSession(id)) {
      try (InputStream in = new FileInputStream(apk); OutputStream out = s.openWrite("newlink", 0, apk.length())) {
        byte[] b = new byte[65536];
        for (int n; (n = in.read(b)) > 0; ) out.write(b, 0, n);
        s.fsync(out);
      }
      // Mutable: the installer adds its answer to the intent.
      int flags = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
      s.commit(PendingIntent.getBroadcast(app, id, new Intent(app, Update.class), flags).getIntentSender());
    }
  }

  @Override
  @SuppressWarnings("deprecation")
  public void onReceive(Context context, Intent intent) {
    if (intent.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, -1) != session) return;   // an earlier one, abandoned
    int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
    Log.i(TAG, "update: installer status " + status + " " + intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
    if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
      Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
      try {
        context.startActivity(confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
      } catch (RuntimeException e) {
        Log.e(TAG, "update: no confirmation screen: " + e);
        state = REFUSED;
      }
    } else if (status == PackageInstaller.STATUS_FAILURE_CONFLICT) {
      state = OTHER_KEY;
    } else if (status != PackageInstaller.STATUS_SUCCESS) {   // a success ends this process
      state = REFUSED;
    }
  }
}
