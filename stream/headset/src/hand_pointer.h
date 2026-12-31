// A bare hand as a pointer in NewLink's own menus: where it aims and how closed its pinch is. Only the OpenXR headers,
// so stream/tools/hand_pointer_test.cpp checks it on the PC.
#pragma once

#include <openxr/openxr.h>

#include <algorithm>
#include <cmath>

struct HandPointer {
  XrPosef aim;     // -Z along the ray, as a controller's aim pose
  float pinch;     // 0 open, 1 closed: the controller's trigger
};

// The ray headsets draw for hands: from a shoulder estimated from the head (17 cm to the side, 20 cm down, 5 cm back,
// turned with the head's yaw only) through the point between the thumb and index knuckles, which a pinch hardly moves
// (as the SteamVR driver does, StreamServer::hand_mode). joints: XR_HAND_JOINT_COUNT_EXT positions.
inline HandPointer PointWithHand(const XrPosef& head, const XrVector3f* joints, bool right) {
  const XrQuaternionf& q = head.orientation;
  float fx = -2 * (q.x * q.z + q.w * q.y), fz = 2 * (q.x * q.x + q.y * q.y) - 1;   // the head's -Z, flat on the floor
  const float n = std::sqrt(fx * fx + fz * fz);
  if (n < 1e-3f) { fx = 0; fz = -1; } else { fx /= n; fz /= n; }
  const float side = right ? 0.17f : -0.17f;
  const XrVector3f shoulder{head.position.x - fz * side - fx * 0.05f, head.position.y - 0.20f,
                            head.position.z + fx * side - fz * 0.05f};
  const XrVector3f &a = joints[XR_HAND_JOINT_THUMB_PROXIMAL_EXT], &b = joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT];
  HandPointer p;
  p.aim.position = {(a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2};
  const float dx = p.aim.position.x - shoulder.x, dy = p.aim.position.y - shoulder.y, dz = p.aim.position.z - shoulder.z;
  const float yaw = std::atan2(-dx, -dz) / 2, pitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz)) / 2;
  p.aim.orientation = {std::cos(yaw) * std::sin(pitch), std::sin(yaw) * std::cos(pitch), -std::sin(yaw) * std::sin(pitch),
                       std::cos(yaw) * std::cos(pitch)};
  const XrVector3f &t = joints[XR_HAND_JOINT_THUMB_TIP_EXT], &i = joints[XR_HAND_JOINT_INDEX_TIP_EXT];
  const float gap = std::sqrt((t.x - i.x) * (t.x - i.x) + (t.y - i.y) * (t.y - i.y) + (t.z - i.z) * (t.z - i.z));
  p.pinch = std::clamp((0.045f - gap) / 0.03f, 0.0f, 1.0f);   // closed at 1.5 cm between the tips, open at 4.5 cm
  return p;
}

// Where the performance overlay goes: beside the left hand, on its outer side and a little above, so that neither the hand
// nor what it holds is covered; level, and facing the head.
inline XrPosef OverlayByHand(const XrVector3f& head, const XrVector3f& hand) {
  float x = hand.x - head.x, z = hand.z - head.z;   // the way one looks at it, flat on the floor
  const float n = std::sqrt(x * x + z * z);
  if (n < 1e-3f) { x = 0; z = -1; } else { x /= n; z /= n; }
  XrPosef p;
  p.position = {hand.x + z * 0.15f, hand.y + 0.06f, hand.z - x * 0.15f};
  const float dx = head.x - p.position.x, dy = head.y - p.position.y, dz = head.z - p.position.z;
  const float yaw = std::atan2(dx, dz) / 2, pitch = -std::atan2(dy, std::sqrt(dx * dx + dz * dz)) / 2;
  p.orientation = {std::cos(yaw) * std::sin(pitch), std::sin(yaw) * std::cos(pitch), -std::sin(yaw) * std::sin(pitch),
                   std::cos(yaw) * std::cos(pitch)};
  return p;
}
