// Meta's body joints (XR_FB_body_tracking, legs from XR_META_body_tracking_full_body) as the joints the PC reads
// (nlp::Body: XR_BD_body_tracking's order and axes). Header only: also built by stream/tools/body_fb_test.cpp.
#pragma once
#include <cstdint>

#include <openxr/openxr.h>

#include "../../src/nl_protocol.h"

struct BodyFbJoint {
  uint32_t bd;           // XrBodyJointBD
  uint32_t fb;           // XrFullBodyJointMETA (the upper body: XrBodyJointFB)
  XrQuaternionf turn;    // the BD axes in Meta's joint: orientation = Meta's x turn
};

// Every BD joint has x to the body's right, y up and z to its back while the body stands in a T-pose (Khronos,
// XrBodyJointBD). Meta's axes differ from joint to joint and are not in its documentation: these are the ones behind
// the joint table of godot_openxr_vendors (MIT) and the T-pose of Godot's humanoid skeleton. An error here would be a
// fixed turn between the tracker and the body part, which games take out when they calibrate.
constexpr float kHalfSqrt2 = 0.70710678f;
constexpr XrQuaternionf kFbTorso{-0.5f, 0.5f, -0.5f, -0.5f};                          // and the right leg
constexpr XrQuaternionf kFbLeftLeg{-0.5f, -0.5f, -0.5f, 0.5f};
constexpr XrQuaternionf kFbLeftArm{kHalfSqrt2, 0, 0, kHalfSqrt2}, kFbRightArm{-kHalfSqrt2, 0, 0, kHalfSqrt2};
constexpr BodyFbJoint kBodyFbJoints[] = {   // the joints the driver has trackers for (driver.cpp, kBodyPoints)
    {XR_BODY_JOINT_PELVIS_BD, XR_BODY_JOINT_HIPS_FB, kFbTorso},
    {XR_BODY_JOINT_SPINE3_BD, XR_BODY_JOINT_CHEST_FB, kFbTorso},
    {XR_BODY_JOINT_LEFT_SHOULDER_BD, XR_BODY_JOINT_LEFT_ARM_UPPER_FB, kFbLeftArm},
    {XR_BODY_JOINT_RIGHT_SHOULDER_BD, XR_BODY_JOINT_RIGHT_ARM_UPPER_FB, kFbRightArm},
    {XR_BODY_JOINT_LEFT_ELBOW_BD, XR_BODY_JOINT_LEFT_ARM_LOWER_FB, kFbLeftArm},
    {XR_BODY_JOINT_RIGHT_ELBOW_BD, XR_BODY_JOINT_RIGHT_ARM_LOWER_FB, kFbRightArm},
    {XR_BODY_JOINT_LEFT_WRIST_BD, XR_BODY_JOINT_LEFT_HAND_WRIST_FB, {1, 0, 0, 0}},
    {XR_BODY_JOINT_RIGHT_WRIST_BD, XR_BODY_JOINT_RIGHT_HAND_WRIST_FB, {0, 0, 0, 1}},
    {XR_BODY_JOINT_LEFT_HIP_BD, XR_FULL_BODY_JOINT_LEFT_UPPER_LEG_META, kFbLeftLeg},
    {XR_BODY_JOINT_RIGHT_HIP_BD, XR_FULL_BODY_JOINT_RIGHT_UPPER_LEG_META, kFbTorso},
    {XR_BODY_JOINT_LEFT_KNEE_BD, XR_FULL_BODY_JOINT_LEFT_LOWER_LEG_META, kFbLeftLeg},
    {XR_BODY_JOINT_RIGHT_KNEE_BD, XR_FULL_BODY_JOINT_RIGHT_LOWER_LEG_META, kFbTorso},
    {XR_BODY_JOINT_LEFT_ANKLE_BD, XR_FULL_BODY_JOINT_LEFT_FOOT_ANKLE_META, {0, -kHalfSqrt2, 0, kHalfSqrt2}},
    {XR_BODY_JOINT_RIGHT_ANKLE_BD, XR_FULL_BODY_JOINT_RIGHT_FOOT_ANKLE_META, {kHalfSqrt2, 0, kHalfSqrt2, 0}},
};

// Fills b's joints from Meta's `count` joints (70 without the legs, 84 with them). The joints Meta does not give, and
// those without a tracker, stay not valid. Returns how many are valid.
inline int BodyFromFb(const XrBodyJointLocationFB* in, uint32_t count, nlp::Body* b) {
  int valid = 0;
  for (const BodyFbJoint& m : kBodyFbJoints) {
    nlp::BodyJoint& o = b->joints[m.bd];
    o = nlp::BodyJoint{};
    if (m.fb >= count) continue;
    const XrQuaternionf &p = in[m.fb].pose.orientation, &q = m.turn;
    const XrVector3f& at = in[m.fb].pose.position;
    o.flags = uint32_t(in[m.fb].locationFlags & 0xF);
    o.pose[0] = p.w * q.x + p.x * q.w + p.y * q.z - p.z * q.y;
    o.pose[1] = p.w * q.y - p.x * q.z + p.y * q.w + p.z * q.x;
    o.pose[2] = p.w * q.z + p.x * q.y - p.y * q.x + p.z * q.w;
    o.pose[3] = p.w * q.w - p.x * q.x - p.y * q.y - p.z * q.z;
    o.pose[4] = at.x; o.pose[5] = at.y; o.pose[6] = at.z;
    valid += (o.flags & 3) == 3;
  }
  return valid;
}
