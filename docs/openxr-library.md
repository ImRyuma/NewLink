# Library: OpenXR games launched from the headset (design note)

Status: beta, built and tried end to end on a PICO 4 Pro (2026-12-12) with Phasmophobia: the PC app's Library tab
(Steam scan with Steam's `appinfo.vdf`, folder scan, games added by hand, a ⋯ menu to hide, remove or change a game's
image), covers (Steam's, the user's or "?"), the headset's cover grid in pages of 12, Library settings in the headset
(render resolution, bitrate, PC sound), launching, "Quit the game" and relaunching, the headset microphone, and the VR
Performance Logger recording these sessions (`runtime-live.json`, VRPL `feature/newlink-openxr`). Other headsets are
not tried yet. It builds on NewLink's OpenXR runtime (`stream/runtime/`). The app bundles that runtime only when built with
`tools/build-app.ps1 -OpenXR`; without it (tester packages) the Library tab is hidden and nothing is scanned.

## Goal

The headset app's home panel offers three choices instead of two:

| Choice | What the PC does | Stream |
|---|---|---|
| SteamVR | starts SteamVR with NewLink's driver | `driver_newlink.dll` |
| Desktop | starts `newlink_desktop.exe` | the PC's screen |
| **Library** (new) | starts the runtime server and sends the list of OpenXR games | NewLink's OpenXR runtime |

In the Library, the user picks a game in the headset and plays it: no SteamVR, nothing to do on the PC. Name in the
UI: "Library" (French: "Bibliothèque").

## Flow

1. Headset: Library → control channel `kLaunch` with a new target `kLibrary = 3` (`stream/src/nl_control.h`).
2. PC app (`app/electron/main.js`, `launch`): like `startDesktop`, pauses the driver if SteamVR runs
   (`setStreamStopped`), spawns `newlink_desktop.exe --runtime 1 --host <headset> --parent <pid>`, answers
   `kStarted`. The headset opens its stream port as for Desktop. Later the runtime server moves out of
   `newlink_desktop` into the single NewLink server; the control flow stays the same.
3. PC app → headset: `kLibrary`, the game list (below). Sent again when it changes.
4. Headset: a list panel (`Panel`), one row per game. Pick → `kLaunchGame {id}`.
5. PC app: starts the game so that it loads NewLink's runtime (see "Launching"), answers `kLaunchGameResult`
   (started, failed, not found).
6. While no game renders, the runtime server sends no video. The headset must then show the Library panel rather than
   the last picture: a new `PcFlags` bit `kGameRunning` (or a stream message) tells it. This also removes the freeze
   seen today when switching games.
7. In a game, the headset menu gets "Back to the library" (the PC closes the game: `kQuitGame`) next to the existing
   entries. A game that quits by itself returns to the Library.

### New control messages (`nl_control.h`, `headset-control.js`)

- `kLibraryList` (14) PC → headset: `LibraryHeader {u32 count}`, then per game `LibraryEntry {u32 id, char name[60]}`;
  the id is the game's index in the list sent. At most `kMaxLibrary` (63) games fit in `kMaxPayload`; more need pages.
  No icons in the first version (they need chunking and a texture cache on the headset).
- `kLaunchGame` (15) headset → PC: `u32 id`, answered by `kLaunchResult` with the target `kGame` (4).
- `kQuitGame` (16) headset → PC: no payload. While a game runs, the PC's `Status` has `kGameRunning`.

Older PCs ignore the new target and answer `kUnsupported`: the headset hides Library for them.

## The library (PC, new `src/service/library.js`)

The library is the user's list of OpenXR games, kept by the NewLink PC app (`src/config/store.js`, with the other
settings) and sent to the headset when it connects (`kLibrary`) and whenever it changes. It is filled three ways, from
the PC app's Library tab:

1. **Steam, by itself**: the OpenXR games among the installed Steam games, found at start and when the Steam
   manifests change.
   - Steam libraries: `steamapps/libraryfolders.vdf`, then each `appmanifest_<appid>.acf` (`appid`, `name`,
     `installdir`).
   - A game counts as OpenXR when its folder holds `openxr_loader.dll` or Unity's `UnityOpenXR.dll` (Unreal ships the
     loader under `Engine/Binaries/ThirdParty/OpenXR`). Files cannot tell every flat game apart: Lethal Company has the
     very same OpenXR files as Phasmophobia without a VR mode, so it is listed and the user hides it. Steam's
     `appinfo.vdf` (VR support, `vr` launch entries) would tell them apart.
   - The VR launch options come from Steam's `appinfo.vdf` (`launch` entries of type `openxr`, else `vr`, for example
     Phasmophobia: `Phasmophobia.exe --enable-vr`); without one, the game's main `.exe` with no options.
2. **"Scan a folder"**: the user picks the folder where they keep their OpenXR games (non-Steam); every game folder
   in it with the files above is added, named after its folder, the user can rename it.
3. **"Add a game"**: any `.exe`, with optional launch options.

Each entry: id, name, store (Steam, folder, manual), `.exe`, arguments, Steam appid if any, on or off (the user can
hide a game). A small list in the app corrects detection mistakes. Other stores (Epic, GOG, Xbox) later.

Tried on this PC (2026-12-12): the scan finds Phasmophobia and Lethal Company (flat, see above) among the Steam games;
VRChat, OVR Toolkit and the other tools are OpenVR and stay with SteamVR.

## Launching a game on NewLink's runtime (open question)

`XR_RUNTIME_JSON` works when NewLink starts the game's `.exe` itself, as in every test so far. Steam games are the
problem: many restart themselves through Steam (`SteamAPI_RestartAppIfNecessary`), and the copy Steam starts does
not inherit the variable. Candidates, to try on two or three real Steam games before building:

| | How | For | Against |
|---|---|---|---|
| A | start the `.exe` with `XR_RUNTIME_JSON` and `SteamAppId=<appid>` (the Steam API then sees it as started by Steam and does not restart it) | no admin, nothing system-wide changes | Steam must run; some DRM or launchers may still restart |
| B | set `XR_RUNTIME_JSON` in the user's environment while the Library is open, start through `steam://rungameid/<appid>` | Steam's own launch (overlay, playtime) | only processes started after the change see it: Steam must be restarted |
| C | make NewLink the active runtime (`HKLM\SOFTWARE\Khronos\OpenXR\1\ActiveRuntime`) while the Library is open, put the previous one back after | works for every game and launcher | writes HKLM (admin), changes other apps' runtime meanwhile; this PoC ruled it out |

A works (2026-12-12): Phasmophobia, started with `XR_RUNTIME_JSON`, `SteamAppId=739630` and
`SteamGameId=739630`, stayed on NewLink's runtime with Steam running, no SteamVR. A first; B and C only for games A
does not suit. Whatever is picked, the PC app restores everything it changed when the Library closes or the app
quits.

## Not in the first version

Other stores (Epic, GOG, Xbox); OpenVR games through an OpenVR-to-OpenXR layer; foveated encoding and the menus'
microphone volume in runtime mode; methods B and C for games that refuse method A (none met yet); games with an
anti-cheat that refuses an unknown OpenXR runtime (VRChat is listed by Steam as OpenXR and is untried).

## Files

- `stream/src/nl_control.h`, `src/service/headset-control.js`: target and messages.
- `app/electron/main.js`: `kLibrary` launch, game list, game start and stop; a Library tab in `app/ui/`;
  `locales/en.json`, `locales/fr.json`.
- `src/service/library.js` (new): Steam scan, OpenXR detection, corrections list; Node tests in `tests/`.
- `stream/headset/src/main.cpp`, the panel: the third choice, the list, "Back to the library", the no-game state.
- `stream/desktop/runtime_stream.cpp`: report whether a game renders.
