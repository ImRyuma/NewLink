// Face and body tracking for the PC (nl_protocol.h Face and Body messages), read from the headset's OpenXR runtime.
//   Body: XR_BD_body_tracking (Khronos registry), the 24-joint skeleton PICO computes from its motion trackers.
//         Or Meta's XR_FB_body_tracking (Quest): the torso and arms from the headset, the hands or controllers and, on
//         Quest 3 and 3S, the cameras; Meta generates the legs. Sent as the same joints (body_fb.h).
//   Face: PICO's own face data (XR_PICO_eye_tracking runtimes, PICO 4 Pro / Enterprise): the 72 expression weights.
//         Its functions are not in the Khronos registry; they are looked up by
//         name, and the app goes on without them on other runtimes.
//         Or Meta's XR_FB_face_tracking2 (Khronos registry; Meta Quest Pro): 70 expression weights, sent as they are.
//         On a Quest without face cameras they come from the microphone, and only the lower face is used.
//         Or HTC's XR_HTC_facial_tracking (Khronos registry; VIVE Focus 3, XR Elite, Focus Vision with HTC's face and
//         eye trackers): 14 eye then 37 lip expression weights, sent as they are.
//   Eyes: XR_FB_eye_tracking_social (Khronos registry; Meta Quest Pro), where each eye looks. Sent with the face, and
//         used for the foveated encoder's gaze.
//   Hands: XR_EXT_hand_tracking (Khronos registry), the 26 joints of each hand; the PC uses them while a controller
//          is put down.
// All are optional: on a runtime without them, Configure does nothing and the reads return false.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>

#include "../../src/nl_protocol.h"
#include "hand_modes.h"

class BodyFace {
 public:
  // Before xrCreateInstance: adds the extensions this needs among those the runtime lists.
  void PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable);
  // After the session is made. runtime_gpa: the runtime's own xrGetInstanceProcAddr when the loader does not pass
  // vendor functions on (may be null).
  void Init(XrInstance instance, XrSession session, PFN_xrGetInstanceProcAddr runtime_gpa);
  // TrackingFlags the PC asks for (StreamConfig.tracking); starts and stops what changed.
  void Configure(uint32_t flags);
  // A face sample newer than the last one read: true and *f filled. view: the head's space (for the eye directions),
  // time: the frame's predicted display time (Meta's face tracking is read for a time).
  bool ReadFace(XrSpace view, XrTime time, nlp::Face* f);
  // Where both eyes look at `time`, from Meta's per-eye tracker, while the PC asks for the gaze (kTrackGaze): a unit
  // direction in `view` (x right, y up, -z ahead). False without it or while the eyes are not tracked.
  bool ReadEyeGaze(XrSpace view, XrTime time, float dir[3]);
  // Where the eyes look, from PICO's or HTC's eye-look weights, while the PC asks for the gaze (kTrackGaze): yaw to the
  // user's right and pitch up, in radians from straight ahead. False without PICO's or HTC's eye data.
  bool ReadEyeLook(float* yaw, float* pitch);
  // The body joints at `time` in `base`: true and *b filled (b->flags says whether they are valid).
  bool ReadBody(XrSpace base, XrTime time, nlp::Body* b);
  // Both hands' joints at `time` in `base`, while the PC asks for them: true and *h filled.
  bool ReadHands(XrSpace base, XrTime time, nlp::Hands* h);
  // The runtime can also make up hands from the controllers held (capsense.h): the trackers made from now on ask for the
  // cameras' only. Needs XR_EXT_hand_tracking_data_source enabled.
  void CameraHandsOnly() { camera_hands_only_ = true; }
  void Shutdown();
  bool body_available() const { return has_body_; }
  bool meta_body_available() const { return has_body_fb_; }
  bool meta_body_inside_out() const { return has_body_fb_ && body_fb_fidelity_; }
  // The PC asks for the body and it comes from Meta's body tracking. Its permission is asked in main.cpp, and
  // the hands then run in wide motion too (Configure).
  bool wants_meta_body() const { return has_body_fb_ && (flags_ & nlp::kTrackBody); }
  bool face_available() const { return has_face_ || has_face_fb_ || htc_face_available(); }
  bool htc_face_available() const { return htc_eye_ != XR_NULL_HANDLE || htc_lip_ != XR_NULL_HANDLE; }
  bool htc_eye_available() const { return htc_eye_ != XR_NULL_HANDLE; }
  bool pico_face_available() const { return has_face_; }
  bool fb_face_available() const { return has_face_fb_; }
  bool fb_eyes_available() const { return has_eyes_fb_; }
  // No cameras on the face or the eyes: Meta guesses the face from the microphone (Quest 2, 3, 3S).
  bool audio_face_available() const { return has_face_fb_ && face_fb_audio_ && !has_eyes_fb_; }
  bool wants_audio_face() const { return audio_face_available() && (flags_ & nlp::kTrackFace); }
  bool hands_available() const { return has_hands_; }
  bool fast_hands_available() const { return has_hands_ && hand_modes_.fast_available(); }
  bool wide_hands_available() const { return has_hands_ && hand_modes_.wide_available(); }
  // The hands run in wide motion (hand_modes.h), which needs kMetaBodyPermission. Granted since the trackers were made:
  // RemakeHands.
  bool wide_hands() const { return wide_hands_; }
  void RemakeHands();

 private:
  PFN_xrVoidFunction Find(const char* name);
  bool SystemProperties(void* chain);
  XrInstance instance_ = XR_NULL_HANDLE;
  XrSession session_ = XR_NULL_HANDLE;
  PFN_xrGetInstanceProcAddr runtime_gpa_ = nullptr;
  bool has_body_ = false, has_face_ = false, has_hands_ = false;   // extensions enabled
  uint32_t flags_ = 0;                          // what runs now
  // Body
  XrBodyTrackerBD body_ = XR_NULL_HANDLE;
  PFN_xrCreateBodyTrackerBD create_body_ = nullptr;
  PFN_xrDestroyBodyTrackerBD destroy_body_ = nullptr;
  PFN_xrLocateBodyJointsBD locate_body_ = nullptr;
  // Body (Meta)
  bool has_body_fb_ = false, body_fb_legs_ = false, body_fb_fidelity_ = false, body_fb_calibration_ = false;
  XrBodyTrackerFB body_fb_ = XR_NULL_HANDLE;
  PFN_xrCreateBodyTrackerFB create_body_fb_ = nullptr;
  PFN_xrDestroyBodyTrackerFB destroy_body_fb_ = nullptr;
  PFN_xrLocateBodyJointsFB locate_body_fb_ = nullptr;
  PFN_xrRequestBodyTrackingFidelityMETA request_fidelity_ = nullptr;
  int body_fb_retry_ = 0;
  void StartBodyFb(bool on);
  bool ReadBodyFb(XrSpace base, XrTime time, nlp::Body* b);
  // Hands
  XrHandTrackerEXT hand_[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
  PFN_xrCreateHandTrackerEXT create_hand_ = nullptr;
  PFN_xrDestroyHandTrackerEXT destroy_hand_ = nullptr;
  PFN_xrLocateHandJointsEXT locate_hand_ = nullptr;
  HandModes hand_modes_;
  bool wide_hands_ = false;     // the hand trackers were asked in wide motion
  bool camera_hands_only_ = false;
  uint32_t hands_state_ = 99;   // last logged: bit 0 left tracked, bit 1 right tracked
  // Face and eyes (Meta). The trackers fail to start until the user grants the face and eye tracking permissions:
  // tried again every few seconds while wanted.
  bool has_face_fb_ = false, has_eyes_fb_ = false;   // extensions enabled and supported
  bool face_fb_audio_ = false;                       // audio-driven face (Quest 3...), when no face cameras
  XrFaceTracker2FB face_fb_ = XR_NULL_HANDLE;
  PFN_xrCreateFaceTracker2FB create_face_fb_ = nullptr;
  PFN_xrDestroyFaceTracker2FB destroy_face_fb_ = nullptr;
  PFN_xrGetFaceExpressionWeights2FB get_weights_fb_ = nullptr;
  XrEyeTrackerFB eyes_fb_ = XR_NULL_HANDLE;
  PFN_xrCreateEyeTrackerFB create_eyes_fb_ = nullptr;
  PFN_xrDestroyEyeTrackerFB destroy_eyes_fb_ = nullptr;
  PFN_xrGetEyeGazesFB get_gazes_fb_ = nullptr;
  int fb_retry_ = 0;
  XrTime fb_last_time_ = 0;
  int fb_eye_state_ = -1;      // last logged: bit 0 left valid, bit 1 right valid
  void StartFb(bool face, bool eyes);
  bool ReadFacePico(nlp::Face* f);
  bool ReadFaceFb(XrSpace view, XrTime time, nlp::Face* f);
  bool ReadEyesFb(XrSpace view, XrTime time, float dir[2][3], bool valid[2]);
  // Face and eyes (HTC). HTC's trackers only start before xrBeginSession, and destroying one makes the runtime crash
  // (found by ALVR): both are made in Init when the headset has them and kept until the session ends.
  bool has_face_htc_ = false;                        // extension enabled
  XrFacialTrackerHTC htc_eye_ = XR_NULL_HANDLE, htc_lip_ = XR_NULL_HANDLE;
  PFN_xrGetFacialExpressionsHTC get_htc_ = nullptr;
  XrTime htc_last_time_ = 0;
  bool ReadHtc(XrFacialTrackerHTC tracker, uint32_t count, float* weights, XrTime* time);
  bool ReadFaceHtc(nlp::Face* f);
  // Face (PICO)
  using SetTrackingMode = XrResult (*)(XrSession, uint32_t);
  using GetFaceData = XrResult (*)(XrSession, int64_t, int32_t, void*);
  SetTrackingMode set_mode_ = nullptr;
  GetFaceData get_face_ = nullptr;
  int64_t last_face_time_ = 0;
  int face_errors_ = 0;
  uint32_t face_mode_ = 0;        // tracking mode asked; set_mode_ failed for it while face_mode_ok_ is false
  bool face_mode_ok_ = false;
  int face_retry_ = 0;
  // Face data check, logged every 10 s: calls, new samples, largest weight seen.
  int face_calls_ = 0, face_new_ = 0;
  float face_max_ = 0;
  int64_t face_report_ns_ = 0;
  // ReadEyeLook statistics, logged every 10 s.
  int64_t look_last_time_ = 0, look_report_ns_ = 0;
  int look_new_ = 0;
  float look_min_x_ = 90, look_max_x_ = -90, look_min_y_ = 90, look_max_y_ = -90;   // degrees
  void ReportFace(const float* weights);
  bool body_logged_ = false;
  int body_state_ = -1;   // last logged: result ok, joints valid, joints tracked, all tracked (see ReadBody)
  // PICO's Motion Tracker state. Its skeleton stays valid with the trackers switched off, so the trackers' own
  // connection state says whether the PC should show any (functions PICO's runtime exports; not in Khronos).
  using GetBodyState = XrResult (*)(XrInstance, int32_t* status, int32_t* error);
  using GetTrackerConnect = XrResult (*)(XrInstance, void* state);
  GetBodyState get_body_state_ = nullptr;
  GetTrackerConnect get_connect_ = nullptr;
  int state_frame_ = 0;
  bool trackers_on_ = true;       // last answer; true while unknown
  std::string state_logged_;
  void CheckTrackers();
};
