# Adding a headset

NewLink ships one headset APK for every brand, and one driver and PC app. This checklist names every place a new
headset touches. Most steps are a table entry, not new code.

## 1. Headset app (`stream/headset/`)

- **Extensions**: `src/xr_vendor.cpp`, `kExtensions`. Add each runtime extension NewLink should use, with the
  capability bit it gives the PC app (`nlc::kFeat*`, `stream/src/nl_control.h`) and the `XrSupport` flag set when it is
  enabled. Extensions are enabled only when the runtime lists them, so an entry never breaks another headset.
- **Controllers**: `src/xr_vendor.cpp`, `ControllerProfiles()`. Add the controller's OpenXR interaction profile,
  guarded by its extension. Every profile gets the same bindings (grip and aim poses, trigger value and touch, squeeze,
  thumbstick with click and touch, A/B/X/Y, menu, haptics). If the new controller lacks one of these paths, the
  runtime rejects the whole profile (`bindings for ...: -<error>` in the log): give it its own binding list.
- **Controller models** (drawn in NewLink's own world: PC list, home screen, desktop, menu): `ControllerModel()`
  (`src/main.cpp`) picks a mesh and its texture in `assets/controllers`, made from the WebXR Input Profiles by
  `stream/tools/convert_webxr_controllers.py --headset` (add the profile to `HEADSET_PROFILES`; needs `etc1tool` from
  the Android SDK's platform-tools). The mesh is drawn at
  the grip pose; check in the headset that it sits on the real controller.
- **Face, eye and body tracking**: `src/body_face.cpp` (vendor APIs resolved with `xrGetInstanceProcAddr`).
- **Manifest**: `AndroidManifest.xml`. Add the vendor's entries next to the others (permissions, `uses-feature`,
  `meta-data`). Entries of other vendors are ignored by each runtime, so never remove one for another.
  - Meta Quest: `com.oculus.intent.category.VR` on the stream activity, and `com.oculus.supportedDevices` meta-data.
  - HTC VIVE: `minWaveSDKVersion` and the `com.htc.vr.content.Num*` meta-data, which the VIVE library uses to list
    the app, and `wave.feature.*` entries that start the Wave runtime's hand, eye and lip tracking. All are in the
    manifest, with the values ALVR's single APK uses on VIVE. Still to check on a VIVE: that the app shows in the
    library, that the window and then the immersive stream open, and that hands work with
    `wave.feature.handtracking` not required (HTC's samples mark it required, which would hide the app on stores for
    headsets without hand tracking).
- **Version**: bump `kAppVersionName` and `kAppVersionCode` (`src/shared.h`) and the manifest's `versionName` and
  `versionCode` together.

## 2. Driver (`stream/driver/driver.cpp`)

- **Family**: `kFamilies` and `FamilyOf()`. A family is a pair of controllers in SteamVR (controller type, input
  profile, render models). Use the Touch controller type and input profile when the buttons are laid out like Touch,
  so that games' Touch bindings apply.
- **Render models**: `LookOf()`. Use SteamVR's own models when they exist (Quest), or convert the controller from the
  WebXR Input Profiles with `stream/tools/convert_webxr_controllers.py`. Each side needs a fitted placement (`PLACE`
  in the script), checked in the headset.
- **Status icons**: `IconSetFor()`. Add a set to `stream/tools/make_icons.py` (`CONTROLLERS`: the WebXR profile and
  a view; `SETS` and `headset_shape()`: the headset seen from the front), then run it with Blender on the WebXR
  Input Profiles folder. It writes every state at 1x and 2x into `resources/icons`.
- **Grip pose**: `GripToTouchPose()` (`server.cpp`). The offset from the runtime's grip pose to the Touch frame was
  measured on PICO controllers. Check it on the new controller, and make it depend on the family if it differs.

## 3. PC app

- **Model**: `src/device/models.js`, `MODELS`. Add the OpenXR system name pattern (longer names first), the
  display name, the drawing (`art`), the front plate colour and the built-in capabilities. Add a case to
  `tests/models.test.js`.
- **Streaming presets**: `presets.json`, `sets`. A set lists the models it serves and replaces the default presets
  (tuned on a PICO 4 Pro) for them; `byModel` changes one preset for one of its models (null removes a key). The first
  preset is the recommended one: a new headset of that model starts from it. Each preset needs a
  `preset.<set>.<id>.description` in every locale (`src/presets/sets.js`). Without a set, the default presets apply.
- **Headset drawing**: `app/ui/app.js`, `ARTS` (silhouette, plate and cameras) and `FRONTS` (plate colours), when the
  headset does not look like an existing drawing. Keep it a simplified original drawing, without brand logos.

## 4. Check on the headset

1. Install the APK. Users never use adb; this is for development only.
2. Read the setup log: `powershell -File tools/headset-log.ps1 -Setup`. It should list the expected extensions,
   `bindings for <profile>: 0` for the new controller, and the capabilities line with the right system name.
3. Stream a game: controller buttons, triggers, sticks and haptics; controller position against the hands (render
   model and grip offset); face, eye and hand tracking if the headset has them.
4. Run the tests (`node tests/run.js`), then update `README.md` (tested headsets).

## Status

| Headset | Headset app | Driver | PC app | Checked on the headset |
|---|---|---|---|---|
| PICO 4, 4 Pro, 4 Ultra, Neo3 | yes | NewLink models | yes | PICO 4 Pro |
| Meta Quest Pro | controllers (Touch Pro), hands, face (`XR_FB_face_tracking2`), eyes (`XR_FB_eye_tracking_social`), manifest | SteamVR's Touch Pro models | yes | runs immersive, trackers start (not yet worn) |
| Meta Quest, Quest 2, 3, 3S | controller profiles (Touch, Touch Plus), hands, audio face tracking, manifest | SteamVR's Touch models | yes | no |
| HTC VIVE Focus 3, XR Elite, Focus Vision | controller profile (Focus 3), face and eyes (`XR_HTC_facial_tracking`), velocities from poses, manifest | Touch bindings, SteamVR's Focus 3 models, ALVR's grip offset | yes | no |
| Samsung Galaxy XR (Android XR) | standard OpenXR only | not yet | yes | no |

Meta Quest Pro (`body_face.cpp`): the face's 70 weights are sent as Meta gives them (`nlp::kFaceFb`), with each
eye's direction, and NewLink's VRCFaceTracking module maps them to Unified Expressions; the eye tracker also gives the
foveated encoder its gaze without restarting the app. Left to do for Quest: a stream worn on the headset (face, eyes,
hands, foveated encoder), and the grip offset of the Touch controllers (`GripToTouchPose()` was measured on PICO's).
For VIVE, written without a headset to check it: HTC's eye and lip trackers are made before `xrBeginSession` and
never destroyed (destroying one crashes the runtime, found by ALVR), and their 14 eye and 37 lip weights go to the PC as
they are (`nlp::kFaceHtc`), mapped by NewLink's VRCFaceTracking module; the eye weights also give the foveated encoder
a gaze. HTC's runtime reports velocities in another frame than the poses, so the headset app works them out from two
poses 10 ms apart, as ALVR does. The driver moves the controllers' grip 2 cm forward (ALVR's VIVE offset) instead of
PICO's. The stream activity carries `com.htc.intent.category.VRAPP`. Left to do for VIVE: a run on a headset (library,
2D window, stream, controllers against the hands, hands, eyes on Focus Vision, face with HTC's tracker) and NewLink's
own Focus 3 render models, whose placement must be fitted in the headset. For Galaxy XR: its controller profile and manifest entries.

Checked for VIVE (December 2026) against ALVR's client and the Khronos OpenXR Inventory (`htc_vive_focus.json`, the
only HTC standalone entry: Focus 3):
- The runtime lists `XR_EXT_hand_tracking`, `XR_EXT_eye_gaze_interaction`, `XR_EXT_performance_settings`,
  `XR_HTC_facial_tracking`, `XR_HTC_vive_focus3_controller_interaction`, `XR_HTC_hand_interaction`,
  `XR_HTC_vive_wrist_tracker_interaction`, `XR_HTC_foveation`, `XR_HTC_passthrough`. Not listed:
  `XR_FB_display_refresh_rate` (the refresh rate comes from `predictedDisplayPeriod`, 90 Hz on all three headsets
  standalone; Focus Vision's 120 Hz is for its DisplayPort mode only), `XR_EXT_local_floor` (the stage space is used)
  and every FB / META layer, foveation and passthrough extension.
- API version 1.0.34 and the Khronos loader, as ALVR on VIVE.
- Every input NewLink binds exists in the Focus 3 profile (ALVR's button set); `squeeze/touch` does not work there,
  and NewLink does not bind it. The right controller's menu is the system button.
- Model names (`ro.product.model`): "VIVE Focus 3", "VIVE XR Series" (XR Elite), "VIVE Focus Vision".
- Manifest: ALVR marks `wave.feature.handtracking` required; HTC's docs only show `required="true"` and do not say
  whether `false` still starts the hand service. NewLink keeps `false` until a VIVE run shows hands work.
- VIVE Ultimate Trackers (`XR_HTC_vive_xr_tracker_interaction`, beta; Focus Vision, XR Elite and Focus 3), written
  without trackers to check them. The extension is not in the Khronos registry: its names come from HTC's OpenXR
  plugin for Unity (`ViveXRTracker.cs`), which binds five fixed slots, `/user/xr_tracker_htc/vive_ultimate_tracker_0`
  to `_4`, so `XR_HTC_path_enumeration` is not needed. HTC asks for ROM 1.0.999.540 or later on XR Elite, and its
  Unity plugin adds `wave.feature.tracker` as required; NewLink has it with `required="false"`, as WiVRn does.
  The extension is enabled, and the trackers' own action set made, only at the app start after a stream asked for them
  (`kTrackVive`); if the runtime refuses any of it, the app goes on with the controllers alone. To check on a headset:
  the log lines `VIVE tracker <slot>: ...`, that the controllers still work with the switch on, that a tracker keeps
  its slot (its SteamVR serial, so its role) after a restart, and that its axes suit SteamVR's.
- Not yet supported: VIVE wrist trackers; HTC passthrough and foveation, which NewLink does not use on any headset.

Apple Vision Pro is recognised by the PC app (`models.js`) but cannot run the headset app: visionOS has no Android or
OpenXR.

## Headsets that cannot run the headset app

- **Oculus Quest (1st generation)**: its last system update predates Horizon OS v69, the minimum for the app's
  2D window and immersive stream (`metavr:uses-metavr-sdk`), and its runtime lacks `XR_EXT_local_floor`. It is left
  out of `com.oculus.supportedDevices`, so stores do not offer the app on it. `models.js` still recognises its name.
- **Apple Vision Pro**: no OpenXR or Android (see `models.js`).
- **Wired PC headsets** (Valve Index, HTC VIVE, VIVE Pro, VIVE Cosmos): they use SteamVR directly. NewLink's driver
  stays inactive in their SteamVR starts (`driver.cpp`, `ShouldActivate`).

## Notes from ALVR for Meta Quest

What ALVR (MIT, `alvr-org/ALVR`, read on 2026-11-30, not copied) does for the Quest line, to check or adopt here:

- **Projection.** OpenVR's `GetProjectionRaw` "top" is the tangent of the *lower* edge (`tan(angleDown)`, negative)
  and "bottom" that of the upper edge (`tan(angleUp)`): ALVR's `fov_to_tangents()`. NewLink had them the other way
  round, which a symmetric PICO hides and an asymmetric Quest shows as a stretched picture (fixed in the driver).
  After `SetDisplayProjectionRaw` ALVR also sends `VREvent_LensDistortionChanged`, and it sets the eye-to-head
  transforms from the headset's view poses (`SetDisplayEyeToHead`) instead of the IPD alone.
- **Model detection** from `ro.product.device`: `hollywood` Quest 2, `seacliff` Quest Pro, `eureka` Quest 3,
  `panther` Quest 3S, `monterey` Quest 1 (Quest 1 needs a legacy OpenXR loader and has no `XR_EXT_local_floor`).
- **Colour.** `XR_FB_color_space` set to REC709 at session start (Meta's default space is wider and makes sRGB
  content look over-saturated).
- **Controller grip offset** for every Quest: 5 mm toward the centre line, 5 mm down, 15 degrees around x (Quest 1:
  13 mm, 5 mm, 20 degrees), mirrored for the right hand.
- **Codecs.** AV1 only on Quest 3 and 3S; 10-bit and the high profile on all of them.
- **Permissions.** `com.oculus.permission.EYE_TRACKING` only on Quest Pro; `FACE_TRACKING` with `RECORD_AUDIO`
  (audio-driven face on Quest 2/3/3S, visual on Quest Pro); `BODY_TRACKING` on Quest 2 and later.
- **Extensions also used:** `XR_FB_display_refresh_rate`, `XR_FB_foveation` + `XR_FB_foveation_configuration`
  (fixed foveated rendering of the stream layer), `XR_FB_passthrough`, `XR_FB_body_tracking`,
  `XR_META_body_tracking_full_body`, `XR_META_simultaneous_hands_and_controllers` (multimodal; not with body
  tracking), `XR_META_detached_controllers`, `XR_EXT_user_presence`.
- **Manifest:** `oculus.software.eye_tracking`, `face_tracking`, `handtracking`, `com.oculus.feature.PASSTHROUGH`,
  `com.oculus.software.body_tracking` features (not required), and the `com.oculus.intent.category.VR` category.

## Notes from Virtual Desktop's VRCFaceTracking module

`guygodin/VirtualDesktop.VRCFaceTracking` (MIT, read on 2026-12-01, not copied):

- It reads a shared-memory block written by the VD Streamer: the 70 `XR_FB_face_tracking2` weights, their two
  confidences, `isEyeFollowingBlendshapesValid`, and each eye's pose with its validity and confidence.
- Eyes: the gaze is each eye's orientation turned into two angles in radians (horizontal, vertical), the same as
  ALVR's module; openness is `1 - (EyesClosed + EyesClosed * LidTightener)`. Eye shapes and brows are only applied
  while `isEyeFollowingBlendshapesValid`, the mouth only while the face is valid.
- Weights mapping: the same as ALVR's (and NewLink's): the upper lip raise minus the nose wrinkle, the upper lip suck
  limited by the upper lip raise, corner pull and slant from `LIP_CORNER_PULLER`, tongue out and tongue tip.
- **It starts whenever the VD Streamer runs**, even with the headset on NewLink, and VRCFaceTracking gives the eyes and
  the face each to the first module that starts: users coming from VD must disable it (the PC app now names it,
  `src/service/vrcft.js`).
