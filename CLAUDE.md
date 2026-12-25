# NewLink: notes for Claude Code

NewLink streams SteamVR from a Windows PC to standalone headsets over Wi-Fi: an Electron PC app, a SteamVR driver
with a built-in streaming server, and a native OpenXR headset app. Tested on the PICO 4 Pro; Quest and VIVE use the
same APK. Everything committed here is in English.

## Map

| Path | What it is |
|---|---|
| `app/` | Electron shell (`electron/`) and UI (`ui/`) |
| `src/service/` | PC services: `engine.js` (driver install, SteamVR settings), `headset-control.js`, `headset-pairing.js`, `steamvr.js`, `diagnostics.js`, `performance.js`, `vrcft.js`, `logger.js` |
| `src/device/models.js` | Headset models (from the OpenXR runtime name) and capabilities |
| `src/config/` | `profiles.js` (per-headset settings), `resolutions.js`, `performance-verdict.js`, `store.js` |
| `stream/src/` | Shared C++: `nl_protocol.h`, `nl_control.h`, `nl_auth.h`, encoders behind `video_encoder.h` (NVENC, D3D12, Media Foundation), `hevc_headers.cpp`, audio |
| `stream/driver/` | `driver_newlink.dll`: `driver.cpp` (devices), `server.cpp` (stream server), `resources/` |
| `stream/headset/` | Headset app (C++, OpenXR, GLES 3). `src/main.cpp`: session and frame loop; `src/xr_vendor.cpp`: vendor extensions, controller profiles |
| `stream/analyzer/` | `newlink_analyzer.exe` (PC encode benchmark; run with SteamVR closed) |
| `stream/runtime/` | OpenXR runtime PoC `newlink-openxr.dll` (VDXR fork, no LibOVR), served by `newlink_desktop --runtime 1` through `src/nl_runtime.h`; see its README |
| `stream/desktop/`, `stream/tools/` | Desktop mode; test programs and `convert_webxr_controllers.py` |
| `vrcft/`, `tests/`, `experimental/` | VRCFaceTracking module; Node tests; unshipped prototypes |

Docs: `docs/adding-a-headset.md`, `stream/DESIGN.md`, `stream/README.md` (driver settings), `stream/headset/README.md`.

## Commands

```
powershell -ExecutionPolicy Bypass -File stream/build.ps1 -Targets driver,newlink_desktop
powershell -ExecutionPolicy Bypass -File stream/headset/build.ps1 [-Install -Device <adb device>]
powershell -ExecutionPolicy Bypass -File tools/build-app.ps1 -ElectronZip <zip> -Sha256 <hash>
powershell -ExecutionPolicy Bypass -File tools/package.ps1   # installer + portable zip in dist/
node tests/run.js   # no Node: ELECTRON_RUN_AS_NODE=1 build\NewLink\NewLink.exe tests\run.js
```

Outputs: `build/stream/newlink` (driver), `build/stream/headset/NewLink.apk`, `build/NewLink/` (app).
Logs: headset `tools/headset-log.ps1 [-Setup|-Errors|-Follow] [-Device <ip>:5555]` (never dump the full logcat);
driver: SteamVR's `vrserver.txt`, lines `[NewLink]`.

## Rules

- **One APK for every brand.** Standard OpenXR first; vendor extensions (PICO/BD, `XR_FB_*`, `XR_META_*`, `XR_HTC_*`)
  only when the runtime lists them, with a fallback (`kFeat*` bits in `xr_vendor.cpp`), resolved with
  `xrGetInstanceProcAddr`. Never link, ship or copy vendor SDK binaries, headers or models. Vendor manifest entries
  must be harmless on other headsets.
- **Plug and play.** No feature may need adb, root, developer mode or sideloading; adb is for dev diagnostics only.
- **No PICO Connect dependency.** NewLink no longer turns `driver_pico` off (`engine.js` restores the user's value).
- **Stay out of other SteamVR setups.** The driver only takes the headset in NewLink's SteamVR (`ShouldActivate`);
  its settings live in `%LOCALAPPDATA%\NewLink`, not `steamvr.vrsettings`.
- **Controller models** come from WebXR Input Profiles (MIT, keep the notice).
- **Deploying the driver:** the app reinstalls it from `build/NewLink/resources/app/steamvr/newlink` at every start;
  update that bundle too.
- **Unknown headsets** keep every option available (`models.js`).
- **VR Performance Logger (VRPL)** lives in ImRyuma/VRPL (checkout `../VRPL`); NewLink bundles the release pinned in
  `tools/vrpl.json` (version + SHA-256), downloaded by `build-app.ps1`. Logger changes go to VRPL: release it, then bump
  `tools/vrpl.json`. The files NewLink writes for it (`driver-live.json`, `live\newlink-headset.json`, `settings.ini`;
  `src/service/logger.js`, `server.cpp`) are read by VRPL's `src/Streamers/NewLink*.cs`: change their format in both
  repositories together. `-VrplDir ../VRPL` bundles a dev build to test both sides.
- **Languages during development: English and French only.** New or changed UI texts go in `locales/en.json` and
  `locales/fr.json`; leave every other file in `locales/` alone (missing keys fall back to English). The other
  languages are brought up to date only when preparing a release (`missingKeys` in `src/i18n/i18n.js` lists what is
  left).

## Saving context

- `stream/headset/src/main.cpp` (~2,700 lines) and `stream/driver/server.cpp` (~1,800 lines): grep, then read the range.
- Never read `stream/driver/resources/rendermodels/` (generated meshes).
- Ignore `private/`, `build/`, `dist/` and untracked root folders unless asked.
