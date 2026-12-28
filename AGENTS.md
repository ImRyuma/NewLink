# Working on NewLink

For everyone who works on NewLink, and for their AI coding agents (Claude Code, Codex, Cursor, Copilot...).

NewLink streams SteamVR from a Windows PC to standalone headsets: an Electron PC app, a SteamVR driver with a built-in
streaming server, and a native OpenXR headset app. Tested on the PICO 4 Pro; Quest and VIVE use the same APK.
Everything in this repository is in English: code, comments, commits, issues and pull requests.

## Testers: report a problem

A good report is worth as much as code. Open one [issue](https://github.com/ImRyuma/newlink/issues) per problem, with:

- the headset, the graphics card, and the NewLink version;
- what you did, what you expected and what happened, and whether it happens every time;
- the support report: Settings > Diagnostics > Create a report, right after the problem. It leaves your Windows user name
  out, but issues are public: read it before you attach it, and remove what you do not want to show.

Never post a pairing code, a password, your home's internet address or a key. For a security hole, only say in the issue
that you found one, without the details: ImRyuma will tell you where to send them.

## Contributors: change something

You do not need write access.

1. For more than a small fix, open an issue first, so that two people do not do the same work.
2. Fork the repository and make a branch from `main` (`fix/...`, `feature/...`, `docs/...`). One subject per branch.
3. Make the change, with a test when it has logic of its own, and run the checks below.
4. Open a pull request to `main`. Say what changes for the user, what you ran, and on which headset you tried it. If you
   had no headset, say so: "not tried in a headset" is a fine answer, a guess is not.
5. ImRyuma reviews it, tries it on a real headset when it touches the picture, the tracking or the sound, and merges it.

All the work on NewLink happens in this repository, ImRyuma's included: one branch and one pull request per problem. If
`main` moves meanwhile, rebase your branch.

NewLink is under the GPL-3.0 (or later). Only bring code you wrote, or code under a permissive licence (MIT, BSD, Apache
2.0) that you name in the pull request, with its notices. Ask in an issue before bringing GPL or LGPL code.

A contributor agreement is being prepared: [CLA.md](CLA.md), a draft for now, with nothing to accept yet. You keep your
copyright, and let ImRyuma also use your code under other licences, including paid, closed-source ones. You can open pull
requests today, but outside code is only merged once the agreement is final and you have accepted it yourself: an AI
agent never accepts it for you. Contributors must be 18 or older; reports and ideas are welcome from everyone.

## Set up and check

Windows 10 or 11. Nothing to install for the tests but Node.js; no `npm install` anywhere.

| To work on | You need |
|---|---|
| PC app, tests | A recent Node.js |
| Driver, desktop mode, OpenXR runtime | Visual Studio 2022 or its Build Tools, with the MSVC x64 tools |
| Headset app | Android SDK (NDK, build-tools, a platform), Java, the OpenXR loader: [stream/headset/README.md](stream/headset/README.md) |

```
powershell -ExecutionPolicy Bypass -File tools/run-tests.ps1                                  # always, a few seconds
powershell -ExecutionPolicy Bypass -File stream/build.ps1 -Targets driver,newlink_desktop     # C++ on the PC
powershell -ExecutionPolicy Bypass -File stream/headset/build.ps1 [-Install -Device <adb device>]
powershell -ExecutionPolicy Bypass -File tools/build-app.ps1 -ElectronZip <zip> -Sha256 <hash>   # see README.md
powershell -ExecutionPolicy Bypass -File tools/package.ps1                                    # installer and portable zip
```

To see the interface without building anything, serve the repository's folder (`python -m http.server 8080 --bind
127.0.0.1`) and open `http://127.0.0.1:8080/app/ui/index.html`: it runs on sample data.

C++ tests are targets of `stream/build.ps1`, and programs in `build/stream` that return 0 when they pass: `warp_test`,
`auth_test`, `keyboard_test`, `update_test`, `pacer_test`, `hand_test`, `body_fb_test`, `chaperone_test`,
`space_warp_test`, `mic_gain_test`, `compositor_test` (needs a GPU). Run the ones near your change. `nl_runtime_test`
must not run while NewLink streams.

Outputs: `build/stream/newlink` (driver), `build/stream/headset/NewLink.apk`, `build/NewLink/` (app).
Logs: `tools/headset-log.ps1 [-Setup|-Errors|-Follow] [-Device <ip>:5555]` for the headset (never dump the full logcat);
SteamVR's `vrserver.txt`, lines `[NewLink]`, for the driver.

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
| `stream/runtime/` | NLXR, the experimental OpenXR runtime `newlink-openxr.dll` (VDXR fork, no LibOVR), served by `newlink_desktop --runtime 1` through `src/nl_runtime.h`; see its README |
| `stream/desktop/`, `stream/tools/` | Desktop mode; test programs and `convert_webxr_controllers.py` |
| `vrcft/`, `tests/`, `experimental/` | VRCFaceTracking module; Node tests; unshipped prototypes |

Docs: `docs/adding-a-headset.md`, `stream/DESIGN.md`, `stream/README.md` (driver settings), `stream/headset/README.md`.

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
- **Security.** Pairing, encryption and the remote link (`nl_auth.h`, `headset-pairing.js`, `remote-link.js`,
  `remote-pairing.js`) only change after an issue about it. Never commit a key, a password, a real serial number, an
  internet address or anyone's personal details; use invented ones in tests.
- **The protocol** (`nl_protocol.h`, `nl_control.h`) is shared by the PC and the headset: a change must keep an older app
  on the other side working, and says so in the pull request.
- **Anti-cheats.** Nothing that hides from, gets round or disables one.

## For AI agents

- Change what was asked and nothing else. No new dependency without an issue about it.
- Never push to `main`, publish a release, or answer issues and pull requests by yourself: your user decides.
- Do not install a driver, start SteamVR, change the registry or run adb on a headset unless your user asked for it.
- Report what you ran and what failed. Never write that something was tried in a headset when it was not.
- `stream/headset/src/main.cpp` (~2,700 lines) and `stream/driver/server.cpp` (~1,800 lines): grep, then read the range.
- Never read `stream/driver/resources/rendermodels/` (generated meshes).
- Ignore `private/`, `build/`, `dist/` and untracked root folders unless asked.
