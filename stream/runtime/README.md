# NewLink OpenXR runtime (proof of concept)

`newlink-openxr.dll` is an OpenXR runtime: an OpenXR game loads it and renders straight for the headset, without
SteamVR. It is a fork of mbucchia's [VirtualDesktop-OpenXR](https://github.com/mbucchia/VirtualDesktop-OpenXR) (VDXR,
MIT) with LibOVR removed: where VDXR calls Virtual Desktop's LibOVR, this runtime talks to a NewLink server process
through `server_link.h`. No Meta, PICO or LibOVR file is used.

## How it works

```
game ── OpenXR ──> newlink-openxr.dll ──(shared memory + D3D11 shared textures)──> newlink_desktop.exe --runtime 1 ──> headset
```

- **Shared memory** (`stream/src/nl_runtime.h`, `Local\NewLinkRuntime`): the server publishes the headset's
  description (FOV, eye offsets, refresh rate, the GPU's LUID, the render and encoded sizes, the edge compression) and
  every tracking sample (head and controllers, the headset's own `Tracking` message); a named event fires at each
  sample and paces `xrWaitFrame`. The headset predicts the head for the time the picture will be shown, but not the
  controllers: the server moves them there from their velocities (`desktop/headset_feedback.h`). Hand
  joints and eye gaze (`Hands`, `Gaze`) are relayed too, once the runtime asks for them (`wanted_tracking`: a game
  made a hand tracker or bound the eye gaze profile). The runtime writes haptics there. Values go through a seqlock
  (`Seq<T>`), one writer per value.
- **Graphics**: as in VDXR, the runtime renders on a D3D11 device of its own on the server's GPU. Swapchain images
  are shared textures made on it and imported into the game's API (Direct3D 11 or 12, Vulkan, OpenGL:
  `d3d11_native.cpp`, `*_interop.cpp`); at `xrEndFrame` the game's queue signals a shared fence that the runtime's
  context waits on.
- **Pictures**: `compositor.cpp` draws the frame's layers in order (projection layers over the whole picture, quad
  layers placed in 3D, with their alpha) into one of 3 slots of shared textures with keyed mutexes (key 0: free,
  key 1: a picture waits). A single GPU pass goes from the swapchain, whatever its format (8-bit, 10-bit, float; MSAA is
  resolved first; OpenGL pictures are flipped), to what the encoder reads: NV12, BT.709, at the encoded size, edges
  compressed. The eyes are those of the first projection layer; a frame of quad layers only (a loading screen) uses the
  headset's own. The slot carries the head pose the game submitted and the time of the tracking sample it came from.
  A thread of the runtime (`gpuWatchLoop`) announces the picture, with another named event, once the GPU has finished
  it. The server takes the latest slot, encodes both eyes at once straight from it (HEVC; NVENC on NVIDIA GPUs; Media
  Foundation on the others, from a copy), sends them as VR video with that pose and time, so the headset reprojects as
  with SteamVR, and frees the slot. The runtime never waits on the server: it skips the slot the server holds.
- **Pacing**: a game whose GPU work takes longer than a display frame would start its frames ever earlier than the GPU
  gets to them, and show old poses. `xrWaitFrame` holds it back so that each frame reaches the GPU just as it becomes
  free (`gpu_pacer.h`, up to two frames ahead for engines that spread a frame over several threads). The headset lets
  one picture wait against network jitter; when its statistics show that one always waits, the server leaves out a
  single picture, which brings all the next ones a display frame forward. The bitrate follows what the network
  carries, as in SteamVR mode (`driver/rate_control.h`).
- **Spaces**: poses come in the headset's stage. `LOCAL` is where the head was at the first valid pose, facing where
  it looked (yaw only); `LOCAL_FLOOR` and `STAGE` are that point on the floor (as VDXR's `STAGE` is Oculus' floor
  origin), so the game's body is under the player wherever they stand. Action spaces use the headset's aim pose, and its grip
  pose; PICO's is moved to where a Touch controller's would be, since games are told they have those.
- **Inputs**: buttons, triggers, grips and sticks from the tracking sample, exposed as the Oculus Touch profile (the
  VDXR mapping code still offers the other profiles' bindings). Haptics are forwarded as protocol pulses. An OpenXR 1.1
  game with bindings for `meta/touch_pro_controller` or `meta/touch_plus_controller` gets that profile when the headset
  has these controllers, with their pressure and finger sensors and Touch Pro's trigger and thumb motors.
- **Extensions**: `XR_KHR_D3D11_enable`, `XR_KHR_D3D12_enable`, `XR_KHR_vulkan_enable` and `enable2`,
  `XR_KHR_opengl_enable`, `XR_EXT_hand_tracking`, `XR_EXT_eye_gaze_interaction`, `XR_FB_display_refresh_rate` (the
  current rate only), `XR_EXT_local_floor`, `XR_KHR_composition_layer_depth` (accepted, unused), the time
  conversions, `XR_KHR_locate_spaces`, `XR_KHR_maintenance1`, `XR_EXT_active_action_set_priority`,
  `XR_KHR_visibility_mask` (always empty: no mask; MSFS 2024 enables it).
- No headset connected: `xrGetSystem` returns `XR_ERROR_FORM_FACTOR_UNAVAILABLE`, so games keep asking.

## Trying it

1. Build: `powershell -ExecutionPolicy Bypass -File stream/build.ps1 -Targets runtime,newlink_desktop`
   (outputs `build/stream/openxr/newlink-openxr.dll` and `.json`, `build/stream/newlink_desktop.exe`).
2. Close the NewLink app and SteamVR (both would also talk to the headset), start the headset app, then:
   `build\stream\newlink_desktop.exe --runtime 1 --host <headset IP> [--eye-size 1472] [--bitrate 60000] [--audio off]`
3. Start the game with this runtime, for that game only (nothing is written to the registry):
   ```powershell
   $env:XR_RUNTIME_JSON = "C:\path\to\newlink\build\stream\openxr\newlink-openxr.json"
   & "C:\path\to\game.exe"
   ```
A ready-made test app: Khronos' `hello_xr` (cubes in the world and in each hand, squeeze to shrink a hand's cube with
haptics), built with its OpenXR loader by `stream/tools/build-hello-xr.ps1` (needs `python -m pip install --user cmake
ninja`) into `build\hello_xr`. Start it with the variable above set: `build\hello_xr\hello_xr.exe -g D3D11` (any key in
its console quits; `-g` also takes D3D12, Vulkan, Vulkan2 and OpenGL). Without a headset, `build\stream\nl_runtime_test.exe --serve 30` stands in for the server and the
headset (fixed head and controller poses) and prints the frames it receives; a file name after the seconds saves a
left eye picture as a BMP.

A test scene of our own, `xr_tester` (`stream/tools/xr_tester.cpp`, built with `-Targets xr_tester`, which copies
the loader from `build\hello_xr` next to it): each controller drawn as boxes whose trigger, grip, stick and buttons
move and light up as they are used, with its axes and aim ray; the hand joints; a dot where the eyes look; and a panel
(a quad layer) with every value and the frame rate. A trigger pulled all the way vibrates its controller. It uses NewLink's
runtime next to it (`openxr\newlink-openxr.json`), so a double click on `build\stream\xr_tester.exe` is enough;
`xr_tester.exe --active` uses the PC's active runtime instead (SteamVR, ...), to compare. A click on the left stick
brings the panel in front of you. When its files are found, each controller is drawn instead as the SteamVR driver's
PICO 4 render model (`stream/driver/resources/rendermodels`, or `--models <dir>`) at the pose the driver gives SteamVR
for the same grip, around the grip axes, to check that hands sit where they do in SteamVR.

In the NewLink app (the Library tab), the runtime is bundled only by `tools/build-app.ps1 -OpenXR`; an app built
without it hides the Library tab.

Log: `%LOCALAPPDATA%\NewLink\openxr-runtime.log`. Self-checks without a headset, each a target of `build.ps1`:
`nl_runtime_test` (plays the server, loads the DLL, checks the pictures, pose and slot handoff, a quad layer, hand
joints and eye gaze; with no `--runtime` server running), `compositor_test` (the colours, edge compression and geometry
of the pictures, against the same computed on the CPU), `gpu_pacer_test` and `headset_feedback_test`.

## Not supported yet

- Layers: cylinder, cube and equirect layers; depth is unused; several projection layers from different poses are
  drawn as if they had the first one's eyes.
- Tracking: face (PICO's weights would need mapping to `XR_FB_face_tracking2`'s), body (`XR_BD_body_tracking` or
  Meta's), hand joint velocities, a real visibility mask (the headset does not send its lens mask), changing the refresh
  rate; display time is "now + one frame", not the headset's predicted time (no PC/headset clock sync).
- No foveated encoding: the edge compression's sharp zone stays in the middle. The menus' microphone volume and mute
  are not applied (the microphone itself goes to the virtual audio cable). Games are launched from NewLink's Library
  (`docs/openxr-library.md`).
- The server writes `%LOCALAPPDATA%\NewLink\runtime-live.json` once a second (the driver's `driver-live.json` format
  plus `source` and `game`) for the VR Performance Logger, and the PC app starts it again if it ends by itself.
- The server is `newlink_desktop.exe` for now; later one NewLink server serves this runtime, SteamVR and desktop mode.
- Tried on a PICO 4 Pro: `hello_xr` on D3D11, D3D12, Vulkan (both), OpenGL; `xr_tester` (controllers, every button,
  haptics, hand tracking, a quad layer); Blender's VR Scene Inspection (OpenGL). Quad layers in real games and
  reconnects mid-game beyond the PICO home are less tried. Phasmophobia (Unity, D3D11) from the Library: launch,
  quit, relaunch.

## Updating the dispatch code

`framework/dispatch.gen.*` come from `framework/dispatch_generator.py` (VDXR's) and the Khronos registry. Set
`OPENXR_SDK_SOURCE` to a checkout of OpenXR-SDK-Source (release-1.1.65 here), add the extension to `EXTENSIONS` and to
the table in `instance.cpp`, then run `python framework/dispatch_generator.py` from this folder.

## Credits

- [VirtualDesktop-OpenXR](https://github.com/mbucchia/VirtualDesktop-OpenXR) and PimaxXR, Matthieu Bucchianeri, MIT
  ([LICENSE-VDXR.md](LICENSE-VDXR.md)). Forked from upstream `main` as it was on 2026-12-12: commit
  `5305c434097ea527dddce9c5135b0394c0418bfc` (2026-12-09, v1.34.14 + 39 commits). The code alone only proves the range
  `2b2497927afe32a7267b1cdc43bbda68ca1f8d84`..`5305c43`: the commits in between touch only what this fork removed
  (LibOVR, Steam Frame). To bring in upstream changes, diff from that commit.
- OpenXR headers, The Khronos Group, Apache 2.0 (`third_party/openxr`).
- XrUtility headers (OpenXR-MixedReality), Microsoft, MIT (`third_party/xr-utility`).
- Vulkan headers (Vulkan-Headers v1.3.296), The Khronos Group, Apache 2.0 or MIT (`third_party/vulkan`); OpenGL
  extension headers, The Khronos Group, MIT (`third_party/opengl`).
