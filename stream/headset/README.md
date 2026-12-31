# NewLink headset app (prototype)

Native Android app (C++, OpenXR, OpenGL ES 3, no Java code) for standalone headsets. It receives NewLink's video
stream from the PC, shows it with OpenXR at the pose each frame was rendered with (the runtime reprojects it to the
current head pose), and sends head and controller tracking back.
Protocol: [../src/nl_protocol.h](../src/nl_protocol.h).

- `src/main.cpp`: OpenXR instance and session, swapchains, controllers, frame loop, tracking and statistics.
- `src/xr_vendor.cpp`: the vendor extensions NewLink uses (PICO, Meta, HTC) and the controller profiles it binds
  (PICO 4, Touch Plus, Touch Pro, VIVE Focus 3, Oculus Touch). See [docs/adding-a-headset.md](../../docs/adding-a-headset.md).
- `src/space_warp.cpp`: space warp (experimental, Quest, off by default): the PC sends every other picture, the Adreno GPU
  measures the motion between the last two (`GL_QCOM_motion_estimation`, the head's turn taken out first) and Meta's
  runtime makes the frames between from it (`XR_FB_space_warp`, with a constant depth). Without either extension, or when
  the runtime refuses, the stream stays as it is.
- `src/decoder.cpp`: one MediaCodec decoder per eye in low-latency mode, decoding into GPU buffers
  (AImageReader / AHardwareBuffer) sampled without a copy.
- `src/net.cpp`: LAN announcement (UDP 9948) and the PC connection (TCP 9947; 9943 and 9944 before, which are ALVR's), and the video on UDP 9947 when the PC sends it there (`../src/udp_video.h`).
- `src/wifi_lock.h`: Android's low-latency Wi-Fi lock (no power saving between packets, no scans) while a PC is
  connected, in both the immersive stream and the desktop window; released when the PC leaves.
- `src/panel.cpp`: the panel (PC list, home screen, menu over the game), drawn with Android's Canvas through JNI
  into a texture shown as an OpenXR quad layer 2 m in front of the user, English or French from the headset's
  language. `src/scene.cpp`: the room around it (floor grid), the veil over the game, the controller ray and the controllers'
  3D models (`assets/controllers`, one per controller profile, from `stream/tools/convert_webxr_controllers.py --headset`),
  drawn at the grip pose in NewLink's own world, not over the game.
- `src/control.cpp`: the control channel with the NewLink PC app (`../src/nl_control.h`): hears the PCs that
  announce themselves on UDP 9946, asks the chosen one (the last one used, by default) to connect on TCP 9945, and
  asks it to start SteamVR. The last PC is kept in the app's private files, so the next start reconnects to it and
  opens on the home screen.
- `src/audio.cpp`: AAudio in low-latency mode: PC sound played from a 30 to 90 ms jitter buffer, microphone sent
  in 10 ms blocks (48 kHz, 16-bit PCM). The microphone only runs while a connected PC asks for it; the permission
  is asked when the app starts (PICO shows its own dialog in VR). It runs in desktop mode too, on the big screen and
  in the window (which asks for the permission itself the first time the PC wants the microphone).

## Build

Needs the Android SDK with the NDK, build-tools and a platform, a Java runtime (Android Studio's is used when
`JAVA_HOME` is not set) and the Khronos OpenXR loader for Android (`org.khronos.openxr:openxr_loader_for_android`,
Apache 2.0, Maven Central; found in the Gradle cache or passed with `-OpenXrAar`):

```
powershell -ExecutionPolicy Bypass -File stream/headset/build.ps1 [-Install -Device <adb device>]
```

The APK is written to `build/stream/headset/NewLink.apk`, signed with a development key created in `build/obj`.
`NewLink.json` next to it holds its version and SHA-256.

### Update from the PC

`tools/build-app.ps1` bundles both files. A paired headset whose app is older is offered the update over the control
channel, on any link (`kUpdateOffer` in `nl_control.h`): the panel's home shows "Update", the headset downloads the APK
(`src/update.h`), checks it, and Android's installer asks the user to confirm (`Update.java`). Android only accepts it
when both APKs are signed with the same key: always build the APK given to testers with the same `dev.keystore` (or the
release key). The Meta Horizon Store refuses the `REQUEST_INSTALL_PACKAGES` permission this needs: remove it from the
manifest for that store.

### Release builds and stores

Stores only accept an update signed with the key of the first version, so a public release is signed with a release
key, created once by the maintainer and kept outside the repository and outside `build/` (a password manager and an
offline copy). Losing it means users must uninstall NewLink to get a new version.

```
keytool -genkeypair -keystore <safe place>
ewlink-release.keystore -alias newlink -keyalg RSA -keysize 4096 -validity 10000 -dname "CN=NewLink"
$env:NEWLINK_KEYSTORE = "<safe place>
ewlink-release.keystore"
$env:NEWLINK_KEYSTORE_PASS = "<its password>"
powershell -ExecutionPolicy Bypass -File stream/headset/build.ps1 -Release
```

The password is read by apksigner from the environment, never from the command line. `-Release` prints the
certificate's SHA-256, which the stores show too.

One APK goes to every store; each one ignores the others' entries. What each store checks:

- Meta Horizon Store: targetSdk 34, `installLocation="auto"`, `com.oculus.supportedDevices`, the VR category on the
  immersive activity, `android.hardware.vr.headtracking`. `RECORD_AUDIO` (the headset microphone sent to the PC) and
  `WAKE_LOCK` (the Wi-Fi lock) need a written reason at submission. Its release checklist also asks for
  `excludeFromRecents="true"` on activities: the stream has it; whether the 2D window needs it is to check at the
  first submission.
- PICO Store: `pvr.sdk.version` (`OpenXR`) and `pxr.sdk.version_code`, without which its upload check rejects an
  OpenXR app.
- VIVEPORT: the `com.htc.vr.content.*` meta-data and `wave.feature.*` entries (see docs/adding-a-headset.md).

## Try it

1. Install the APK (developer mode, `adb install`), start NewLink from the headset's library.
2. On the PC: `build/stream/nl_test.exe [headset-ip]` (built by `stream/build.ps1 -Targets nl_test`) streams a test
   picture and prints the headset's info, tracking, buttons and statistics.

Logs: `adb logcat -s NewLink`.

Trackers without a PC: `adb shell setprop debug.newlink.tracking <flags>` runs the face, eye and hand trackers as a
stream would (`TrackingFlags`, `nl_protocol.h`: 1 face, 2 eyes, 8 hands, 16 gaze; 27 for all of them) and logs what
they give once per second (`test tracking:` lines). `0` stops them. The headset must be worn (or its proximity sensor
covered) for the session to run.

A headset plugged into another PC is reached through that PC's adb server: `adb -H <pc> -P 5037 ...`, and the scripts
take `-AdbHost <pc>` (`build.ps1 -Install -AdbHost <pc>`, `tools/headset-log.ps1 -AdbHost <pc>`).

### Panel

- Without a picture from the PC the panel is shown: PC list on the first start, then straight to the home screen
  (three cards: SteamVR, the Library, the desktop) once the last PC answers.
- Desktop: the PC's screen in the floating window, with the Windows cursor drawn in by the PC, a bar of screens and
  "Big screen". The system sets the window's size in space (PICO keeps its resize API for its own apps), so "Big
  screen" hands the stream to the VR view: the PC's streamer waits 20 s for the headset to come back, the VR view
  shows the screen on a virtual screen with the same bar under it: screens, width (1.4 to 4 m, kept as
  `desktopSize`), "Leave big screen" (back to the window, which takes the stream again) and "Leave the desktop".
  `setprop debug.newlink.click <n>:<x>:<y>` clicks that bar too (panel pixels, the bar is y 728 to 800;
  with the keyboard shown, 422 to 494 in the VR view, the keyboard under it).
- Desktop keyboard (`src/keyboard.h`): the bar's keyboard button shows and hides it, above the bar in the window (the
  PC's screen shrinks to the room left), under it in the VR view. AZERTY when the headset is in French, else QWERTY;
  the `é{€` key shows French accents and symbols for one key. Shift, Ctrl, Alt and Win are for the next key only (press
  Win twice for the Start menu). Each key goes to the PC whole, with its modifiers (`kKeyPress`), so none can stay
  held there; the PC types characters as Unicode, whatever its own layout, and shortcuts as virtual keys
  (`../desktop/keys.h`). A PC app from before it ignores the keys. `stream/build.ps1 -Targets keyboard_test` checks
  both sides; `keyboard_test --inject` also types into a text box it opens.
- During a game, a long press (0.6 s) on the left controller's menu button opens the menu and keeps the controllers'
  input from the game; a short press still reaches the game. The menu shows the stream (picture, bitrate, decoding)
  and the headset's own settings, kept in the app's files (`menu-settings.txt`, `src/menu_settings.h`):
  - Post-Sharpening (on the headset, after decoding; the PC app's Pre-Sharpening works before encoding): Auto (what
    NewLink on the PC asks for), off, low, medium, high, max. Disabled while PICO's super
    resolution sharpens the picture instead.
  - Colours: Auto, natural, vivid, saturated.
  - PC sound: the volume of the PC's sound on the headset, by steps of 10 %.
  - Microphone: on or muted (silence is sent, so the PC's playback stays steady). Disabled when the PC does not use
    the microphone.
  - Local dimming (only where the runtime offers `XR_META_local_dimming`, the Quest Pro): on by default; deeper
    blacks, with some glow around bright objects.
- Passthrough (`src/passthrough.cpp`; the button under every screen of the panel, also in the window once the VR view has run
  once and found what the runtime offers): "Around you" shows the real room instead of the virtual one behind the
  panel (PC list, home, Library, waiting screen) and behind the desktop's big screen. `XR_FB_passthrough` on Quest and
  PICO, `XR_HTC_passthrough` on VIVE, else the `ALPHA_BLEND` blend mode; the button is absent without any of them. On
  Quest the boundary is hidden meanwhile (`XR_META_boundary_visibility`) and comes back with the virtual room or a
  game's picture. Log lines `passthrough:` and `boundary:`.
  - Chroma key (`src/chroma_key.h`): in a game, the pixels near a colour (green, blue, magenta, black, or any hue) show the
    real room, with a tolerance and a soft edge. It is a program of its own for the video, built when first switched on:
    nothing changes when off. PICO's super resolution pauses meanwhile (it may not keep the transparency); the
    boundary stays. `stream/build.ps1 -Targets chroma_key_test` checks the colours.
- Colour space: where the runtime offers `XR_FB_color_space`, the app tells it the picture is Rec.709 (what the PC
  encodes), so a wide-gamut panel such as the Quest Pro's converts it instead of stretching the colours.
  `adb shell setprop debug.newlink.colorspace <n>` (XrColorSpaceFB value) picks another one to compare; the log line
  `colour space:` shows the panel's own space and the one used.
- Pointing: the ray of the hand that last pressed its trigger, trigger to click.
- Test without controllers: `adb shell setprop debug.newlink.click <n>:<x>:<y>` clicks at panel pixel (x, y)
  (1280 × 800) once per new `<n>`; `adb shell setprop debug.newlink.menu <n>` opens the menu over the game once per new
  `<n>`.
- Look: night-blue background, indigo-to-violet accent (`panel.cpp`, colour constants), NewLink's logo in the header
  (`assets/icon-256.png`, packed as `@drawable/logo`), the floating window in one flat colour, shared building blocks
  (header with the logo, connection chip, buttons, rows of choices).
- The PC side is `src/service/headset-control.js`, started by the PC app. Every connection starts from the PC, so
  Windows Firewall needs no rule.
- Pairing (`src/pairing.cpp`, `../src/nl_auth.h`): a PC that is not paired gets a 6-digit code on the panel, typed in
  the NewLink PC app; three wrong codes and a new one is drawn. The keys are kept in the app's files (`paired_pcs`);
  the stream (`net.cpp`) and the control channel accept only a PC that proves it has one.
- Checked on PICO 4 Pro with a test PC (screen captures, test clicks): list, connection, home screen, Start SteamVR
  request and answer, reconnection to the last PC after a restart, waiting screen when the PC is gone. Not yet
  checked: the ray and trigger with the controllers in hand, the menu over a real game.

## Status

Measured on PICO 4 Pro (PICO OS 5.13, runtime "Pico(XRT)" 3.0.1) over Wi-Fi, with an RTX 4070 Laptop:

- OpenXR through the standard Khronos loader, stage space, 1504 × 1504 recommended per eye, 90 Hz, FOV ±0.907 rad.
- Test picture 1504 × 1504 per eye, HEVC, 90 fps: every frame decoded, decode 2.3 to 2.5 ms, network round trip
  2 to 4 ms, tracking received at 90 Hz. Picture checked on the headset (orientation, colours, both eyes).

With SteamVR (driver_newlink with `headsetApp` = `newlink`): SteamVR Home and the dashboard shown in both eyes at
90 fps, 1504 px per eye, encode 4.2 to 5 ms per eye, decode about 4.4 ms, about 32 Mb/s per eye.

Frame pacing (`src/frame_pacer.h`): the SteamVR vsync is locked to the headset's frames, and its offset follows
the headset's slack (time between a picture being ready and the frame that shows it). Measured over 60 s each with
SteamVR Home, headset not worn:

| | pictures replaced before being shown | slack 5th percentile / average / 95th |
|---|---|---|
| steady PC clock (`frameSync` 0) | 10.6 % (9.6 per second) | 0.8 / 3.5 / 6.6 ms |
| locked to the headset (`frameSync` 1) | 3.3 % (3.0 per second) | 1.9 / 4.9 / 7.5 ms |

The remaining replacements come in short bursts (Wi-Fi or SteamVR timing spikes, 95th percentile up to 10 ms).
A first version aimed the minimum slack and kept sliding the phase (cycles of about 10 s); the 5th percentile with
a dead band is stable. Windows sleeps follow the system timer (up to 15.6 ms) and sent frames in bursts: the pacer
uses a high-resolution waitable timer.

Audio (`nl_test --audio --mic`, then with SteamVR): PC sound 100 blocks per second, 22 to 40 ms buffered in the
headset, no underrun; microphone 100 blocks per second, stopped as soon as the PC disconnects. Not yet listened to
with the headset worn.

Echo (`nl_test --tone --mic`: chords from the headset's speakers at full volume, 2 s on and 2 s off, microphone level
compared between the two). The PICO 4's audio DSP cancels its speakers' echo itself (Qualcomm Fluence, with the
speaker output as echo reference):

| Input preset | Microphone while the signal plays, above silence |
|---|---|
| voice communication (default: echo cancellation and noise suppression) | none (-2 dB) |
| voice recognition (`micNoiseSuppression` 0) | none (-2 dB) |
| generic | none (-4 dB) |
| unprocessed | 7.5 dB |
| camcorder, voice performance | 26 dB (-33 dBFS: the microphone does hear the speakers) |

NewLink's microphone denoise switch is `micNoiseSuppression`. While the
microphone runs, `dumpsys media.audio_flinger` shows Qualcomm Fluence's "Acoustic Echo Canceler" and "Noise
Suppression" effects attached with voice communication, and none with voice recognition (`micNoiseSuppression` 0):
the switch does turn the noise suppressor off. Its strength is not measured: with a noise source outside the headset
(`nl_test --mic --pc-signal noise --pc-device <PC output>`, a monitor's speakers about a metre away), the noise is
only 3 dB above the room in unprocessed mode, and the processed presets also apply automatic gain, which moves the
levels by 10 to 15 dB from one run to the next. That needs a louder source close to the headset, or a voice over noise.

Checked with SteamVR and the PC app (headset not worn): the microphone switch and device list in Settings > Streaming
write `micDevice` ("" when automatic, "off", or the chosen output); with "off" the headset never starts its
microphone, with a device it plays on that device, and `micNoiseSuppression` 0 reaches the headset (voice recognition
preset).

To do: Opus instead of raw PCM, a panel showing the status
and the PC list, NewLink virtual audio devices on Windows (needs a signed driver).

## Links to the PC

- **Wi-Fi or Ethernet at home**: the PC announces itself, the headset answers, the PC connects (`nl_control.h`).
- **USB cable**: the panel's "USB cable" button opens Android's USB tethering screen (`Links.java`). With the switch on,
  Windows sees a network adapter through its built-in driver and everything works as on Wi-Fi; the headset prefers the
  cable and leaves Wi-Fi for it unless SteamVR or a game runs. No developer mode, unlike ALVR's `adb forward`, and no
  driver of our own, unlike PICO Connect's accessory mode. The button hides where the headset has no such screen.
- **The PC's own Wi-Fi** (off by default, Settings > General in the PC app): NewLink turns Windows' mobile hotspot on, in
  5 GHz when the card can (`src/service/hotspot.js`), and puts back what Windows had when it closes. The headset joins it
  in its Wi-Fi settings; the PC announces itself there like on any network.
- **Internet** (off by default, Settings > General in the PC app): the headset learns the PC's address and certificate at
  home, then calls it when it does not hear it. TLS connections wait at the PC and carry the control channel and the
  stream (`src/service/remote-link.js`), both sides proving the pairing key first. TCP port 9949, opened with UPnP
  (`src/service/upnp.js`) or forwarded by hand. An operator that shares its addresses (CGNAT) cannot be reached.
  In "Internet" mode the headset still joins the PC over the local network while it has no address for it, or when its
  call has no answer for 15 s: that is where it learns the address.
  A PC can also be reached without ever being near it: "Enter an address" under the PC list. The headset first checks
  whether it is one it is paired with; if not, it shows a 6-digit code to type in NewLink on that PC
  (`RemoteCall.java`, `src/service/remote-pairing.js`). It then stays in the PC list.
