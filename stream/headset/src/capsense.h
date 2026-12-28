// The fingers of hands that hold Quest controllers, worked out by the headset from the controllers' touch sensors
// ("capsense"): XR_EXT_hand_tracking with the controller as its source (XR_EXT_hand_tracking_data_source), as an empty
// hand or wrapped around the controller (XR_EXT_hand_joints_motion_range). Sent to the PC as nlp::kFingers.
#pragma once
#include <android/log.h>
#include <openxr/openxr.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "../../src/nl_protocol.h"

class Capsense {
 public:
  // XR_EXT_hand_tracking itself is enabled by body_face.cpp. True: the extensions are there and enabled.
  bool PickExtensions(const std::vector<XrExtensionProperties>& exts, std::vector<const char*>* enable) {
    int found = 0;
    for (const char* name : {XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME, XR_EXT_HAND_JOINTS_MOTION_RANGE_EXTENSION_NAME})
      for (auto& e : exts) found += !std::strcmp(e.extensionName, name);
    if (found < 2) return false;
    for (const char* name : {XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME, XR_EXT_HAND_JOINTS_MOTION_RANGE_EXTENSION_NAME})
      if (std::none_of(enable->begin(), enable->end(), [&](const char* n) { return !std::strcmp(n, name); })) enable->push_back(name);
    return true;
  }
  void Init(XrInstance instance, XrSession session) {
    session_ = session;
    xrGetInstanceProcAddr(instance, "xrCreateHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&create_));
    xrGetInstanceProcAddr(instance, "xrDestroyHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&destroy_));
    xrGetInstanceProcAddr(instance, "xrLocateHandJointsEXT", reinterpret_cast<PFN_xrVoidFunction*>(&locate_));
  }
  bool available() const { return create_ && destroy_ && locate_; }

  // Both hands' joints, each in its controller's grip space, while `wanted` (starts and stops the trackers). True when
  // at least one hand holds a controller that gives them.
  bool Read(bool wanted, const XrSpace grip[2], XrTime time, uint32_t range, nlp::Hands* out) {
    if (wanted != on_) {
      on_ = wanted;
      wanted ? Start() : Shutdown();
    }
    if (!on_) return false;
    *out = nlp::Hands{};
    out->time = time;
    out->joint_count = nlp::kHandJoints;
    for (int h = 0; h < 2; h++) {
      if (!hand_[h] || !grip[h]) continue;
      XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT] = {};
      XrHandTrackingDataSourceStateEXT source{XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT};
      XrHandJointLocationsEXT l{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &source};
      l.jointCount = XR_HAND_JOINT_COUNT_EXT;
      l.jointLocations = joints;
      XrHandJointsMotionRangeInfoEXT mr{XR_TYPE_HAND_JOINTS_MOTION_RANGE_INFO_EXT};
      mr.handJointsMotionRange = range == nlp::kFingersOnController ? XR_HAND_JOINTS_MOTION_RANGE_CONFORMING_TO_CONTROLLER_EXT
                                                                    : XR_HAND_JOINTS_MOTION_RANGE_UNOBSTRUCTED_EXT;
      XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, &mr};
      li.baseSpace = grip[h];
      li.time = time;
      if (XR_FAILED(locate_(hand_[h], &li, &l)) || !l.isActive || !source.isActive ||
          source.dataSource != XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT)
        continue;
      out->flags[h] = 1;
      for (uint32_t j = 0; j < nlp::kHandJoints; j++) {
        nlp::HandJoint& o = out->joints[h][j];
        const XrPosef& p = joints[j].pose;
        o = {uint32_t(joints[j].locationFlags & 0xF),
             {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w, p.position.x, p.position.y, p.position.z},
             joints[j].radius};
        if ((o.flags & 3) != 3) out->flags[h] = 0;   // a joint without a pose would bend the hand out of shape
      }
    }
    const uint32_t state = out->flags[0] | out->flags[1] << 1;
    if (state != logged_) {
      logged_ = state;
      Log("fingers from the controllers: left %s, right %s", (state & 1) ? "yes" : "no", (state & 2) ? "yes" : "no");
    }
    return state != 0;
  }
  void Shutdown() {
    for (auto& h : hand_)
      if (h) { destroy_(h); h = XR_NULL_HANDLE; }
  }

 private:
  template <class... A>
  static void Log(const char* f, A... a) { __android_log_print(ANDROID_LOG_INFO, "NewLink", f, a...); }
  void Start() {
    for (int h = 0; h < 2; h++) {
      XrHandTrackingDataSourceEXT source = XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT;
      XrHandTrackingDataSourceInfoEXT info{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr, 1, &source};
      XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, &info};
      ci.hand = h == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
      ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
      const XrResult r = create_ ? create_(session_, &ci, &hand_[h]) : XR_ERROR_FUNCTION_UNSUPPORTED;
      if (XR_FAILED(r)) hand_[h] = XR_NULL_HANDLE;
      Log("fingers from the controllers: %s tracker %d", h == 0 ? "left" : "right", int(r));
    }
  }

  XrSession session_ = XR_NULL_HANDLE;
  bool on_ = false;
  uint32_t logged_ = 0;
  XrHandTrackerEXT hand_[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
  PFN_xrCreateHandTrackerEXT create_ = nullptr;
  PFN_xrDestroyHandTrackerEXT destroy_ = nullptr;
  PFN_xrLocateHandJointsEXT locate_ = nullptr;
};
