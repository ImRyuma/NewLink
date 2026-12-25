// The sensors and motors only some Quest controllers have (nlp::ExtraInputs, nlp::LocalHaptics): Touch Pro's thumb rest
// force, stylus tip and trigger and thumb motors (XR_FB_touch_controller_pro), Touch Plus's trigger force
// (XR_META_touch_controller_plus), and how the index lies on the trigger of both. The component names are the
// extensions' own: OpenXR 1.1 renamed them (stylus, trigger_curl/value...), and NewLink is an OpenXR 1.0 app.
#pragma once
#include <openxr/openxr.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../../src/nl_protocol.h"

class TouchExtras {
 public:
  // Before the action set is attached. XR_NULL_HANDLE actions (a runtime that refused them) are left out everywhere.
  void MakeActions(XrActionSet set, const XrPath hands[2]) {
    auto make = [&](XrAction* a, const char* name, XrActionType type) {
      XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
      ai.actionType = type;
      std::strcpy(ai.actionName, name);
      std::strcpy(ai.localizedActionName, name);
      ai.countSubactionPaths = 2;
      ai.subactionPaths = hands;
      if (XR_FAILED(xrCreateAction(set, &ai, a))) *a = XR_NULL_HANDLE;
    };
    make(&thumbrest_force_, "thumbrest_force", XR_ACTION_TYPE_FLOAT_INPUT);
    make(&stylus_force_, "stylus_force", XR_ACTION_TYPE_FLOAT_INPUT);
    make(&trigger_force_, "trigger_force", XR_ACTION_TYPE_FLOAT_INPUT);
    make(&trigger_curl_, "trigger_curl", XR_ACTION_TYPE_FLOAT_INPUT);
    make(&trigger_slide_, "trigger_slide", XR_ACTION_TYPE_FLOAT_INPUT);
    make(&haptic_[nlp::kMotorTrigger], "haptic_trigger", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    make(&haptic_[nlp::kMotorThumb], "haptic_thumb", XR_ACTION_TYPE_VIBRATION_OUTPUT);
  }

  // Adds the bindings `profile` has beyond the common ones; none for the other controllers.
  void AddBindings(XrInstance instance, const char* profile, std::vector<XrActionSuggestedBinding>* b) const {
    const bool pro = !std::strcmp(profile, "/interaction_profiles/facebook/touch_controller_pro");
    if (!pro && std::strcmp(profile, "/interaction_profiles/meta/touch_controller_plus")) return;
    for (const char* hand : {"/user/hand/left", "/user/hand/right"}) {
      auto add = [&](XrAction a, const char* path) {
        XrPath p;
        if (a && XR_SUCCEEDED(xrStringToPath(instance, (std::string(hand) + path).c_str(), &p))) b->push_back({a, p});
      };
      add(trigger_curl_, pro ? "/input/trigger/curl_fb" : "/input/trigger/curl_meta");
      add(trigger_slide_, pro ? "/input/trigger/slide_fb" : "/input/trigger/slide_meta");
      if (pro) {
        add(thumbrest_force_, "/input/thumbrest/force");
        add(stylus_force_, "/input/stylus_fb/force");
        add(haptic_[nlp::kMotorTrigger], "/output/haptic_trigger_fb");
        add(haptic_[nlp::kMotorThumb], "/output/haptic_thumb_fb");
      } else {
        add(trigger_force_, "/input/trigger/force");
      }
    }
  }

  // After xrSyncActions. False when there is nothing to tell the PC: no such controller, now or in the last sample.
  bool Read(XrSession session, const XrPath hands[2], int64_t time, nlp::ExtraInputs* out) {
    *out = {};
    out->time = time;
    bool any = false;
    for (int h = 0; h < 2; h++) {
      auto value = [&](XrAction a, bool* active) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = a;
        gi.subactionPath = hands[h];
        XrActionStateFloat s{XR_TYPE_ACTION_STATE_FLOAT};
        const bool on = a && XR_SUCCEEDED(xrGetActionStateFloat(session, &gi, &s)) && s.isActive;
        if (active) *active = on;
        return on ? s.currentState : 0.0f;
      };
      nlp::ExtraHand& e = out->hand[h];
      bool pro = false, plus = false;   // each of these two is bound on one kind of controller only
      e.thumbrest_force = value(thumbrest_force_, &pro);
      e.trigger_force = value(trigger_force_, &plus);
      e.stylus_force = value(stylus_force_, nullptr);
      e.trigger_curl = value(trigger_curl_, nullptr);
      e.trigger_slide = value(trigger_slide_, nullptr);
      e.controller = pro ? nlp::kTouchPro : plus ? nlp::kTouchPlus : nlp::kNoExtras;
      any = any || pro || plus;
    }
    const bool send = any || had_;
    had_ = any;
    return send;
  }

  // From the network thread.
  void Queue(const nlp::LocalHaptics& h) {
    std::lock_guard<std::mutex> l(mu_);
    if (queue_.size() < 64) queue_.push_back(h);
  }
  // From the frame thread, while the session has the focus. The values are the game's own: checked, as the main motor's.
  void Play(XrSession session, const XrPath hands[2]) {
    std::vector<nlp::LocalHaptics> q;
    {
      std::lock_guard<std::mutex> l(mu_);
      q.swap(queue_);
    }
    for (const auto& h : q) {
      if (h.hand > 1 || h.motor >= nlp::kMotorCount || !haptic_[h.motor] || !std::isfinite(h.amplitude) ||
          !std::isfinite(h.duration_s) || !std::isfinite(h.frequency))
        continue;
      XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
      hi.action = haptic_[h.motor];
      hi.subactionPath = hands[h.hand];
      if (h.amplitude <= 0) {
        xrStopHapticFeedback(session, &hi);
        continue;
      }
      XrHapticVibration v{XR_TYPE_HAPTIC_VIBRATION};
      v.amplitude = std::min(h.amplitude, 1.0f);
      v.duration = h.duration_s > 0 ? XrDuration(std::min(h.duration_s, 2.0f) * 1e9) : XR_MIN_HAPTIC_DURATION;
      v.frequency = h.frequency > 0 && h.frequency <= 500 ? h.frequency : XR_FREQUENCY_UNSPECIFIED;
      xrApplyHapticFeedback(session, &hi, reinterpret_cast<XrHapticBaseHeader*>(&v));
    }
  }

 private:
  XrAction thumbrest_force_ = XR_NULL_HANDLE, stylus_force_ = XR_NULL_HANDLE, trigger_force_ = XR_NULL_HANDLE,
           trigger_curl_ = XR_NULL_HANDLE, trigger_slide_ = XR_NULL_HANDLE, haptic_[nlp::kMotorCount] = {};
  bool had_ = false;
  std::mutex mu_;
  std::vector<nlp::LocalHaptics> queue_;
};
