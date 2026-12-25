// NewLink OpenXR runtime: hand joints (XR_EXT_hand_tracking), eye gaze (XR_EXT_eye_gaze_interaction, the pose part;
// the action plumbing is in action.cpp and space.cpp) and the display refresh rate (XR_FB_display_refresh_rate), from
// the headset's Hands, Gaze and HeadsetInfo messages relayed by the server (nl_runtime.h). The runtime asks the server
// for hands and gaze only once a game uses them (ServerLink::WantTracking).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pch.h"

#include "log.h"
#include "runtime.h"
#include "utils.h"

namespace newlink_openxr {

    using namespace newlink_openxr::log;
    using namespace newlink_openxr::utils;
    using namespace xr::math;

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrCreateHandTrackerEXT
    XrResult OpenXrRuntime::xrCreateHandTrackerEXT(XrSession session,
                                                   const XrHandTrackerCreateInfoEXT* createInfo,
                                                   XrHandTrackerEXT* handTracker) {
        if (createInfo->type != XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (!has_XR_EXT_hand_tracking) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (createInfo->hand != XR_HAND_LEFT_EXT && createInfo->hand != XR_HAND_RIGHT_EXT) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        if (createInfo->handJointSet != XR_HAND_JOINT_SET_DEFAULT_EXT) {
            return XR_ERROR_FEATURE_UNSUPPORTED;
        }

        auto* tracker = new HandTracker{createInfo->hand};
        {
            std::unique_lock lock(m_actionsAndSpacesMutex);
            m_handTrackers.insert((XrHandTrackerEXT)tracker);
        }
        m_wantedTracking |= nlp::kTrackHands;
        m_server.WantTracking(m_wantedTracking);
        Log("Hand tracking used (%s hand)\n", createInfo->hand == XR_HAND_LEFT_EXT ? "left" : "right");

        *handTracker = (XrHandTrackerEXT)tracker;
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrDestroyHandTrackerEXT
    XrResult OpenXrRuntime::xrDestroyHandTrackerEXT(XrHandTrackerEXT handTracker) {
        std::unique_lock lock(m_actionsAndSpacesMutex);
        if (!m_handTrackers.count(handTracker)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        delete (HandTracker*)handTracker;
        m_handTrackers.erase(handTracker);
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrLocateHandJointsEXT
    XrResult OpenXrRuntime::xrLocateHandJointsEXT(XrHandTrackerEXT handTracker,
                                                  const XrHandJointsLocateInfoEXT* locateInfo,
                                                  XrHandJointLocationsEXT* locations) {
        if (locateInfo->type != XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT ||
            locations->type != XR_TYPE_HAND_JOINT_LOCATIONS_EXT) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        std::shared_lock lock(m_actionsAndSpacesMutex);
        if (!m_handTrackers.count(handTracker) || !m_spaces.count(locateInfo->baseSpace)) {
            return XR_ERROR_HANDLE_INVALID;
        }
        if (locations->jointCount != XR_HAND_JOINT_COUNT_EXT) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        XrHandJointVelocitiesEXT* velocities = nullptr;
        for (auto entry = reinterpret_cast<XrBaseOutStructure*>(locations->next); entry; entry = entry->next) {
            if (entry->type == XR_TYPE_HAND_JOINT_VELOCITIES_EXT) {
                velocities = reinterpret_cast<XrHandJointVelocitiesEXT*>(entry);
            }
        }
        if (velocities && velocities->jointCount != XR_HAND_JOINT_COUNT_EXT) {
            return XR_ERROR_VALIDATION_FAILURE;
        }

        const int side = ((HandTracker*)handTracker)->hand == XR_HAND_LEFT_EXT ? 0 : 1;
        nlp::Hands hands{};
        XrPosef originToBase = Pose::Identity();
        const bool tracked = m_server.GetHands(&hands) && (hands.flags[side] & 1) &&
                             hands.joint_count == XR_HAND_JOINT_COUNT_EXT &&
                             Pose::IsPoseValid(locateSpace(*m_originSpace,
                                                           *(Space*)locateInfo->baseSpace,
                                                           locateInfo->time,
                                                           originToBase));

        locations->isActive = tracked ? XR_TRUE : XR_FALSE;
        for (uint32_t i = 0; i < XR_HAND_JOINT_COUNT_EXT; i++) {
            XrHandJointLocationEXT& joint = locations->jointLocations[i];
            if (tracked) {
                const nlp::HandJoint& in = hands.joints[side][i];
                joint.locationFlags = in.flags & 0xF;
                joint.pose = Pose::Multiply(nlPoseToXrPose(in.pose), originToBase);
                joint.radius = in.radius;
            } else {
                joint.locationFlags = 0;
                joint.pose = Pose::Identity();
                joint.radius = 0;
            }
            if (velocities) {
                // shortcut: no joint velocities (the protocol has none); compute them from successive samples if a
                // game needs them.
                velocities->jointVelocities[i].velocityFlags = 0;
                velocities->jointVelocities[i].linearVelocity = {};
                velocities->jointVelocities[i].angularVelocity = {};
            }
        }

        return XR_SUCCESS;
    }

    // The eye gaze pose (XR_EXT_eye_gaze_interaction): from the head, looking where the eyes look.
    XrSpaceLocationFlags OpenXrRuntime::getEyeGazePose(XrTime time, XrPosef& pose) const {
        nlp::Gaze gaze{};
        if (!m_server.GetGaze(&gaze) || !(gaze.flags & 1)) {
            return 0;
        }
        XrPosef headPose;
        if (!Pose::IsPoseValid(getHmdPose(time, headPose, nullptr))) {
            return 0;
        }
        const XrVector3f dir = Normalize(XrVector3f{gaze.dir[0], gaze.dir[1], gaze.dir[2]});
        // Up is the head's up unless the eyes look straight up or down.
        const XrVector3f up = std::abs(dir.y) > 0.99f ? XrVector3f{0, 0, 1} : XrVector3f{0, 1, 0};
        pose = Pose::Multiply(Pose::LookAt({0, 0, 0}, dir, up), headPose);
        return XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT |
               XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    }

    bool OpenXrRuntime::isActionEyeTracker(const std::string& fullPath) const {
        return fullPath == "/user/eyes_ext/input/gaze_ext/pose" || fullPath == "/user/eyes_ext/input/gaze_ext";
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrEnumerateDisplayRefreshRatesFB
    // NewLink: the headset's current rate only (the protocol cannot change it yet).
    XrResult OpenXrRuntime::xrEnumerateDisplayRefreshRatesFB(XrSession session,
                                                             uint32_t displayRefreshRateCapacityInput,
                                                             uint32_t* displayRefreshRateCountOutput,
                                                             float* displayRefreshRates) {
        if (!has_XR_FB_display_refresh_rate) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        *displayRefreshRateCountOutput = 1;
        if (displayRefreshRateCapacityInput && displayRefreshRates) {
            displayRefreshRates[0] = m_displayRefreshRate;
        }
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrGetDisplayRefreshRateFB
    XrResult OpenXrRuntime::xrGetDisplayRefreshRateFB(XrSession session, float* displayRefreshRate) {
        if (!has_XR_FB_display_refresh_rate) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        *displayRefreshRate = m_displayRefreshRate;
        return XR_SUCCESS;
    }

    // https://www.khronos.org/registry/OpenXR/specs/1.0/html/xrspec.html#xrRequestDisplayRefreshRateFB
    XrResult OpenXrRuntime::xrRequestDisplayRefreshRateFB(XrSession session, float displayRefreshRate) {
        if (!has_XR_FB_display_refresh_rate) {
            return XR_ERROR_FUNCTION_UNSUPPORTED;
        }
        if (!m_sessionCreated || session != (XrSession)1) {
            return XR_ERROR_HANDLE_INVALID;
        }
        // 0: the runtime's choice.
        if (displayRefreshRate != 0 && std::abs(displayRefreshRate - m_displayRefreshRate) > 0.5f) {
            return XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
        }
        return XR_SUCCESS;
    }

} // namespace newlink_openxr
