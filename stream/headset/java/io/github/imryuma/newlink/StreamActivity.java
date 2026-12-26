// The NewLink headset app's immersive activity: the SteamVR stream. Its own class only so that the manifest can
// declare it as a VR activity next to the app's floating window (android.app.NativeActivity); both run the same
// native code (libnewlink.so, main.cpp), which tells them apart by this class name.
// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.imryuma.newlink;

public class StreamActivity extends android.app.NativeActivity {
    // Android shows one permission dialog at a time and drops a request made meanwhile, without telling the native code.
    // Both only touched on the UI thread.
    private final java.util.ArrayDeque<String[]> waiting = new java.util.ArrayDeque<>();
    private boolean asking;

    // Called by RequestPermissions (window_app.cpp), from any thread.
    public void queuePermissions(final String[] names) {
        runOnUiThread(() -> {
            waiting.add(names);
            askNext();
        });
    }

    private void askNext() {
        if (asking || waiting.isEmpty()) return;
        asking = true;
        requestPermissions(waiting.remove(), 1);
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        super.onRequestPermissionsResult(code, names, results);
        asking = false;
        askNext();
    }
}
