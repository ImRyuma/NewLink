// Bare-hand thumb gestures in NewLink's panel (XR_META_hand_tracking_microgestures, Quest): swipes over the side of the
// index finger move from button to button, a thumb tap clicks.
//
// They exist only in the hand interaction profile (XR_EXT_hand_interaction). An app that binds it gets the hands through
// it, no longer as if they were controllers: the pose, the ray and the pinch are bound here too, and the palm pinch that
// stands for the menu button is read from XR_FB_hand_tracking_aim. So nothing here is enabled until the user switches the
// gestures on in the headset's menu, and then from the next start of the VR view.
#pragma once
#include <android/log.h>
#include <openxr/openxr.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

class Microgestures {
 public:
  enum Gesture { kNone = -1, kLeft, kRight, kForward, kBackward, kTap, kCount };

  // Whether the runtime offers them; `wanted`: the user's switch, enables them.
  void PickExtensions(const std::vector<XrExtensionProperties>& exts, bool wanted, std::vector<const char*>* enable) {
    auto listed = [&](const char* name) {
      for (auto& e : exts) if (!std::strcmp(e.extensionName, name)) return true;
      return false;
    };
    available_ = listed(XR_META_HAND_TRACKING_MICROGESTURES_EXTENSION_NAME) && listed(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    on_ = available_ && wanted;
    if (!on_) return;
    enable->push_back(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    enable->push_back(XR_META_HAND_TRACKING_MICROGESTURES_EXTENSION_NAME);
    aim_ = listed(XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME) && listed(XR_EXT_HAND_TRACKING_EXTENSION_NAME);   // the latter enabled by body_face.cpp
    if (aim_) enable->push_back(XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME);
  }
  bool available() const { return available_; }
  // The gestures' own action set, to attach with the others (null: off). Active only while the panel is shown.
  XrActionSet set() const { return set_; }

  // Makes the actions and binds the profile, before the action sets are attached. grip, aim, trigger: the controllers'.
  void Init(XrInstance instance, XrSession session, XrAction grip, XrAction aim, XrAction trigger) {
    if (!on_) return;
    XrActionSetCreateInfo si{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(si.actionSetName, "newlink_thumb");
    std::strcpy(si.localizedActionSetName, "NewLink thumb gestures");
    if (XR_FAILED(xrCreateActionSet(instance, &si, &set_))) { set_ = XR_NULL_HANDLE; return; }
    static const char* const kNames[kCount] = {"swipe_left", "swipe_right", "swipe_forward", "swipe_backward", "tap_thumb"};
    std::vector<XrActionSuggestedBinding> b;
    auto bind = [&](XrAction a, const std::string& input) {
      for (const char* hand : {"/user/hand/left/input/", "/user/hand/right/input/"}) {
        XrPath p;
        if (a && XR_SUCCEEDED(xrStringToPath(instance, (hand + input).c_str(), &p))) b.push_back({a, p});
      }
    };
    for (int g = 0; g < kCount; g++) {
      XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
      ai.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
      std::strcpy(ai.actionName, kNames[g]);
      std::strcpy(ai.localizedActionName, kNames[g]);
      if (XR_FAILED(xrCreateAction(set_, &ai, &actions_[g]))) actions_[g] = XR_NULL_HANDLE;
      bind(actions_[g], std::string(kNames[g]) + "_meta/click");
    }
    bind(grip, "grip/pose");
    bind(aim, "aim/pose");
    bind(trigger, "pinch_ext/value");
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    xrStringToPath(instance, "/interaction_profiles/ext/hand_interaction_ext", &sb.interactionProfile);
    sb.countSuggestedBindings = uint32_t(b.size());
    sb.suggestedBindings = b.data();
    const XrResult r = xrSuggestInteractionProfileBindings(instance, &sb);
    if (aim_) {
      PFN_xrCreateHandTrackerEXT create = nullptr;
      xrGetInstanceProcAddr(instance, "xrCreateHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&create));
      xrGetInstanceProcAddr(instance, "xrDestroyHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&destroy_));
      xrGetInstanceProcAddr(instance, "xrLocateHandJointsEXT", reinterpret_cast<PFN_xrVoidFunction*>(&locate_));
      XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
      ci.hand = XR_HAND_LEFT_EXT;
      ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
      if (!create || !destroy_ || !locate_ || XR_FAILED(create(session, &ci, &left_))) left_ = XR_NULL_HANDLE;
    }
    __android_log_print(ANDROID_LOG_INFO, "NewLink", "thumb gestures: bindings %d, menu gesture %s", int(r), left_ ? "yes" : "no");
  }

  // The gesture either hand has just finished, after xrSyncActions with set().
  Gesture Read(XrSession session) const {
    for (int g = 0; set_ && g < kCount; g++) {
      XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
      gi.action = actions_[g];
      XrActionStateBoolean s{XR_TYPE_ACTION_STATE_BOOLEAN};
      if (gi.action && XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &s)) && s.isActive && s.changedSinceLastSync && s.currentState)
        return Gesture(g);
    }
    return kNone;
  }

  // The left hand makes the headset's menu gesture (palm towards the face, pinch).
  bool MenuPressed(XrSpace base, XrTime time) const {
    if (!left_) return false;
    XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointLocationsEXT l{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &aim};
    l.jointCount = XR_HAND_JOINT_COUNT_EXT;
    l.jointLocations = joints;
    XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
    li.baseSpace = base;
    li.time = time;
    return XR_SUCCEEDED(locate_(left_, &li, &l)) && l.isActive && (aim.status & XR_HAND_TRACKING_AIM_MENU_PRESSED_BIT_FB);
  }

  void Shutdown() {   // the actions go with the instance
    if (left_) destroy_(left_);
    left_ = XR_NULL_HANDLE;
  }

 private:
  bool available_ = false, on_ = false, aim_ = false;
  XrActionSet set_ = XR_NULL_HANDLE;
  XrAction actions_[kCount] = {};
  XrHandTrackerEXT left_ = XR_NULL_HANDLE;
  PFN_xrDestroyHandTrackerEXT destroy_ = nullptr;
  PFN_xrLocateHandJointsEXT locate_ = nullptr;
};
