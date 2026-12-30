// Meta's two modes of the bare-hand tracking (XR_EXT_hand_tracking), both off unless the PC asks for them:
//   Fast motion: XR_META_hand_tracking_frequency_hint, one hint for the whole session, changed at any time.
//   Wide motion: XR_META_hand_tracking_wide_motion_mode2, or the older XR_META_hand_tracking_wide_motion_mode where the
//   runtime lists only that one. Asked when a hand tracker is made: outside the cameras' view, the hands then come from
//   the headset's body tracking, which needs the kMetaBodyPermission permission.
#pragma once
#include <android/log.h>
#include <openxr/openxr.h>

#include <cstring>
#include <vector>

constexpr const char* kMetaBodyPermission = "com.oculus.permission.BODY_TRACKING";

class HandModes {
 public:
  void PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable) {
    auto listed = [&](const char* name) {
      for (auto& e : exts) if (!std::strcmp(e.extensionName, name)) return true;
      return false;
    };
    auto add = [&](const char* name) {
      for (const char* n : *enable) if (!std::strcmp(n, name)) return;
      enable->push_back(name);
    };
    if (!listed(XR_EXT_HAND_TRACKING_EXTENSION_NAME)) return;
    fast_ = listed(XR_META_HAND_TRACKING_FREQUENCY_HINT_EXTENSION_NAME);
    if (fast_) add(XR_META_HAND_TRACKING_FREQUENCY_HINT_EXTENSION_NAME);
    if (listed(XR_META_HAND_TRACKING_WIDE_MOTION_MODE2_EXTENSION_NAME) && listed(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME)) {
      wide_ = 2;
      add(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);
      add(XR_META_HAND_TRACKING_WIDE_MOTION_MODE2_EXTENSION_NAME);
    } else if (listed(kWideMotion1)) {
      wide_ = 1;
      add(kWideMotion1);
    }
  }
  void Init(XrInstance instance) {
    if (fast_) xrGetInstanceProcAddr(instance, "xrSetHandTrackingFrequencyHintMETA", reinterpret_cast<PFN_xrVoidFunction*>(&set_hint_));
  }
  bool fast_available() const { return set_hint_ != nullptr; }
  bool wide_available() const { return wide_ != 0; }

  // A hint: the runtime may ignore it. Refused: the hands stay at their normal rate.
  void SetFast(XrSession session, bool on) {
    if (!set_hint_ || on == fast_on_) return;
    fast_on_ = on;
    const XrResult r = set_hint_(session, on ? XR_HAND_TRACKING_FREQUENCY_HINT_HIGH_META : XR_HAND_TRACKING_FREQUENCY_HINT_DEFAULT_META);
    __android_log_print(ANDROID_LOG_INFO, "NewLink", "tracking: fast motion hands %s (%d)", on ? "on" : "off", int(r));
  }

  // Makes a hand tracker, in wide motion when `wide`; refused in wide motion, a normal one.
  XrResult Create(PFN_xrCreateHandTrackerEXT create, XrSession session, XrHandTrackerCreateInfoEXT ci, bool wide,
                  XrHandTrackerEXT* out) const {
    if (wide && wide_) {
      XrHandTrackingDataSourceEXT sources[] = {XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT,
                                               XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_WIDE_MOTION_META};
      const XrHandTrackingDataSourceInfoEXT info2{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr, 2, sources};   // instead of ci's
      const WideMotionInfo1 info1{kTypeWideMotionInfo1, ci.next, 1};
      XrHandTrackerCreateInfoEXT wci = ci;
      wci.next = wide_ == 2 ? static_cast<const void*>(&info2) : &info1;
      const XrResult r = create(session, &wci, out);
      __android_log_print(ANDROID_LOG_INFO, "NewLink", "tracking: wide motion hands, version %d: %d", wide_, int(r));
      if (XR_SUCCEEDED(r)) return r;
    }
    return create(session, &ci, out);
  }

 private:
  // The older extension is not in the Khronos headers: its name, type number and layout as Meta documents them; its
  // only mode is 1 ("high fidelity body tracking").
  static constexpr const char* kWideMotion1 = "XR_META_hand_tracking_wide_motion_mode";
  static constexpr XrStructureType kTypeWideMotionInfo1 = XrStructureType(1000539000);
  struct WideMotionInfo1 { XrStructureType type; const void* next; int32_t mode; };

  bool fast_ = false, fast_on_ = false;
  int wide_ = 0;   // the wide motion extension enabled: 0 none, 1 or 2
  PFN_xrSetHandTrackingFrequencyHintMETA set_hint_ = nullptr;
};
