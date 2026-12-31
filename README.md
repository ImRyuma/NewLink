<p align="center">
  <img src="assets/icon-256.png" alt="NewLink logo" width="128" height="128">
</p>

<h1 align="center">NewLink</h1>

<p align="center">
  <b>Stream your SteamVR games from a Windows PC to a standalone headset over Wi-Fi.</b><br>
  Its own SteamVR driver, its own streaming server, its own headset app. Free and open source.
</p>

<p align="center">
  <img alt="Status: coming soon" src="https://img.shields.io/badge/status-coming%20soon-8b5cf6">
  <img alt="PC: Windows 10 and 11" src="https://img.shields.io/badge/PC-Windows%2010%20%7C%2011-3b82f6">
  <img alt="Headsets: PICO, Meta Quest and VIVE" src="https://img.shields.io/badge/headsets-PICO%20%7C%20Meta%20Quest%20%7C%20VIVE-14b8a6">
  <img alt="License: GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-64748b">
  <img alt="100% vibe coded with AI" src="https://img.shields.io/badge/100%25-vibe%20coded%20with%20AI-f97316">
</p>

> [!NOTE]
> **NewLink is coming soon.** There is no download yet. The first public release will be published here once it is
> polished enough for everyday play. Until then, this page shows what NewLink does and what is being worked on.

> [!TIP]
> **100% vibe coded.** Every line of NewLink, from the SteamVR driver to the headset app and this page, was written
> with AI ([Claude Code](https://claude.com/claude-code) by Anthropic). [ImRyuma](https://github.com/ImRyuma) directs
> the project, decides what it should do and tests every build on real headsets.

<p align="center">
  <img src="docs/images/home.png" alt="NewLink home screen with a connected PICO 4 Pro, live statistics and streaming presets" width="880">
</p>

## Why NewLink

- **Everything in one app.** No other streaming software on the PC, no account. NewLink installs its own SteamVR
  driver and talks to its own headset app.
- **Plug and play.** Install NewLink on the PC and the NewLink app on the headset, type the 6-digit code shown in the
  headset once, and play. No developer mode, no cable, no command line.
- **A sharp picture.** HEVC or H.264 up to 300 Mb/s with an adaptive bitrate, sharpening before encoding, and
  **edge compression**: a sharp picture, lighter at the rim. On headsets with eye tracking, **foveated encoding**
  sends at full resolution only what you look at, for a higher resolution at the same cost.
- **Tuned for each headset.** Every headset model gets its own presets and remembers its own settings. Options a
  headset cannot use are left out.
- **Made to find problems.** A built-in performance analysis tells you which resolution your PC can carry, and the
  VR Performance Logger records each session to explain a stutter or a crash afterwards.

## A look at the app

<table>
  <tr>
    <td width="50%"><img src="docs/images/streaming.png" alt="Streaming settings: resolution, bitrate, adaptive bitrate and codec"></td>
    <td width="50%"><img src="docs/images/tracking.png" alt="Tracking settings: face tracking, VRCFaceTracking module and full body trackers"></td>
  </tr>
  <tr>
    <td align="center"><b>Streaming</b>: resolution, bitrate and codec, with a warning when a setting is too heavy for your PC</td>
    <td align="center"><b>Tracking</b>: face and eye tracking for VRCFaceTracking, hands, and full body trackers</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/home-quest.png" alt="Home screen with a Meta Quest 3 and its own streaming presets"></td>
    <td width="50%"><img src="docs/images/logger.png" alt="VR Performance Logger page with recorded sessions"></td>
  </tr>
  <tr>
    <td align="center"><b>Per-headset presets</b>: a Meta Quest 3 gets presets made for its panels and its chip</td>
    <td align="center"><b>VR Performance Logger</b>: every session recorded, with a time-chart viewer</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/links.png" alt="Hotspot and remote access settings, with the bitrate away from home"></td>
    <td width="50%"><img src="docs/images/library.png" alt="Library page with a list of OpenXR games"></td>
  </tr>
  <tr>
    <td align="center"><b>Connection</b>: a hotspot made by the PC, or the internet when away from home</td>
    <td align="center"><b>Library</b> (experimental): OpenXR games started from the headset, without SteamVR</td>
  </tr>
</table>

<p align="center">
  <img src="docs/images/home-dark.png" alt="NewLink home screen in the dark theme" width="880"><br>
  <sub>Several themes, including a dark one, and 10 languages. The pictures show the real interface with sample data.</sub>
</p>

## Features

**Streaming**
- HEVC or H.264, up to 300 Mb/s, with an adaptive bitrate that follows the Wi-Fi link.
- Edge compression around a sharp centre, and foveated encoding: with eye tracking, a circle at full resolution
  follows your eyes and the rest is sent at a lower one, so the resolution can go up.
- Sharpening on the PC before encoding, colour modes, and the headset's own quality filters when it has them.
- Desktop mode: your PC screen in the headset, with the mouse following the pointer.

**OpenXR games without SteamVR (experimental)**
- NLXR is NewLink's own OpenXR runtime for the PC: an OpenXR game talks to it directly, and SteamVR does not run.
- It takes games made with Direct3D 11, Direct3D 12, Vulkan or OpenGL.
- The Library finds the OpenXR games among the installed Steam games, takes others from a folder or an `.exe`, and
  starts them from the headset.
- SteamVR stays the way to play everything else. NLXR and the Library are left out of ordinary builds for now
  ([docs/openxr-library.md](docs/openxr-library.md)).

**Ways to connect**
- The home Wi-Fi, a USB cable, or a Wi-Fi hotspot made by the PC when there is no router.
- Away from home, over the Internet: off by default, encrypted, and without a server in between.

**Tracking**
- Face and eye tracking sent to VRCFaceTracking through NewLink's own module.
- Hand tracking with fingers when the controllers are put down.
- PICO Motion Tracker body points as SteamVR trackers; on Quest, Meta's body tracking gives the same points (the legs are
  generated, not tracked; not yet tried in a headset).

**Sound**
- The PC sound in the headset (all outputs, or only the ones you pick).
- A performance overlay beside your left hand: frame rate, latency and its parts, bitrate, Wi-Fi, battery (NewLink's menu over the game).
- The headset microphone in Windows, through a free virtual audio cable that NewLink finds by itself.

**Ease of use**
- One profile per headset, with presets made for each model.
- Performance analysis of your PC: which resolutions and frame rates it can encode in time.
- PC diagnostics at a glance: graphics card, Windows, SteamVR and network.
- SteamVR can be started from the headset.
- A getting-started guide, several themes, and 10 languages: English, French, German, Spanish, Italian, Brazilian
  Portuguese, Russian, Japanese, Korean and Simplified Chinese.

## Headsets

NewLink uses one headset app for every brand, built on standard OpenXR. Vendor features are used only when the
headset offers them.

| Headset | Status |
|---|---|
| PICO 4 Pro | Main test headset: streaming, face and eye tracking, body trackers |
| PICO 4, PICO 4 Ultra, PICO Neo 3 | Expected to work with the same app |
| Meta Quest Pro | In testing, with eye-tracked foveated encoding |
| Meta Quest 2, Quest 3, Quest 3S | Presets ready, testing next |
| HTC VIVE Focus Vision, XR Elite | In testing: both connect and stream |
| HTC VIVE Focus 3 | Does not start yet |

## Roadmap

**Being worked on now**
- Testing on Meta Quest headsets, starting with the Quest Pro, and on HTC VIVE headsets.
- NLXR and the Library.
- Sharper text and fewer artefacts in dark scenes.
- A cleaner microphone level on every headset.

**Before the first release**
- A signed Windows installer.
- The headset app in the headset stores (Meta, then PICO and VIVEPORT), so that no sideloading is needed.

**Later**
- 10-bit HEVC and AV1 for smoother gradients.

## Requirements

- Windows 10 or 11, with a graphics card that has hardware video encoding (tested on NVIDIA GeForce RTX).
- SteamVR (not for OpenXR games started from the Library).
- A 5 GHz or 6 GHz Wi-Fi network, with the PC wired to the router; or a USB cable.

## Building from source

The source is here for anyone who wants to read or build it. Day-to-day use will only need the release.

1. Download `electron-v33.2.0-win32-x64.zip` and `SHASUMS256.txt` from the
   [Electron v33.2.0 release](https://github.com/electron/electron/releases/tag/v33.2.0).
2. Build the SteamVR driver (MSVC x64 build tools):
   `powershell -ExecutionPolicy Bypass -File stream/build.ps1 -Targets driver,newlink_desktop`
3. Build the app:
   `powershell -ExecutionPolicy Bypass -File tools/build-app.ps1 -ElectronZip <zip> -Sha256 <hash from SHASUMS256.txt>`
4. Run `build\NewLink\NewLink.exe`.

The headset app builds with `stream/headset/build.ps1` ([stream/headset/README.md](stream/headset/README.md)). More
details: [stream/README.md](stream/README.md) for the driver and stream settings, [stream/DESIGN.md](stream/DESIGN.md)
for the design, and [docs/adding-a-headset.md](docs/adding-a-headset.md) to add a headset. Tests:
`powershell -File tools/run-tests.ps1`.

The VR Performance Logger lives in its own repository, [ImRyuma/VRPL](https://github.com/ImRyuma/VRPL).

## Test and contribute

Testers and contributors are welcome, with or without an AI agent. [AGENTS.md](AGENTS.md) says how to report a problem,
build NewLink, check a change and propose it. Outside code is merged only once the [contributor agreement](CLA.md), a draft
for now, is final and accepted.

## Made with AI

NewLink is a 100% vibe-coded project: the code, the tests and the documentation were written by an AI coding agent,
[Claude Code](https://claude.com/claude-code), from ImRyuma's ideas, feedback and tests on real headsets. Claude is
listed as a contributor for that reason. Bug reports and feedback from players are what steer the next changes.

## Privacy

NewLink collects nothing: no account, no statistics, no server of its own. By default, the only request it makes on the
internet is the update check against this repository's releases, and the stream, the control channel and the face data
stay on your local network and your PC. That local stream is not encrypted: use a network you trust.

"Play away from home" is the exception, and is off until you turn it on. The picture, the sound, the tracking and the
microphone then travel over the internet, straight between your headset and your PC, encrypted (TLS). For that, NewLink
asks your router to open a port (TCP 9949) to your PC, and to close it when you turn the option off or quit NewLink.

Only paired headsets get the PC's picture, and only paired PCs get the headset's tracking and microphone.

## Use at your own risk

NewLink changes SteamVR's settings (its driver becomes the headset driver while you use it) and can stream beyond the
usual limits, for example at high bitrates. It is provided as is, without any warranty (see the GPL-3.0 licence,
sections 15 and 16). Uninstalling NewLink puts SteamVR's settings back.

## Licence

NewLink is free software under the [GNU General Public License v3.0 or later](LICENSE).

`third_party/openvr/openvr_driver.h` is Valve's OpenVR header, under its own BSD 3-clause licence
([third_party/openvr/LICENSE](third_party/openvr/LICENSE)). The controller models come from the WebXR Input Profiles
(MIT, see `stream/driver/resources/rendermodels/`). `third_party/nvenc/nvEncodeAPI.h` is NVIDIA's NVENC API header
(MIT, notice at the top of the file); the encoder itself comes with the NVIDIA display driver.
The OpenXR runtime in `stream/runtime/` is forked from mbucchia's VirtualDesktop-OpenXR and PimaxXR (MIT,
[stream/runtime/LICENSE-VDXR.md](stream/runtime/LICENSE-VDXR.md)); it uses the Khronos OpenXR headers (Apache 2.0,
`third_party/openxr`), Microsoft's XrUtility headers (MIT, `third_party/xr-utility`) and Khronos' Vulkan and OpenGL
headers (`third_party/vulkan`, Apache 2.0 or MIT; `third_party/opengl`, MIT).

## Trademarks

NewLink is an independent project. It is not affiliated with, endorsed by or supported by PICO, ByteDance, Meta, HTC
or Valve, and it does not include or redistribute their software. PICO, Meta Quest, VIVE and SteamVR are trademarks
of their respective owners, used here only to describe compatibility.
