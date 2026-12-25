// What the OpenXR runtime's server (runtime_stream.cpp) makes of the headset's statistics (nlp::Stats, once a second)
// and of its controllers. SteamVR mode does it otherwise: the driver's vsync follows the headset's frames, SteamVR
// predicts the controllers, and the driver places them (server.cpp, GripToTouchPose); it only uses PredictController for
// the user's setting.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <DirectXMath.h>

#include <algorithm>
#include <cstdint>

#include "../src/nl_protocol.h"

namespace newlink {

// The headset shows the pictures in order and lets one wait behind the one it shows, against network jitter. After a
// hiccup one keeps waiting for good, and every picture is shown a display frame later than it could be. Leaving out a
// single picture empties that queue.
class QueueDrain {
 public:
  // How much longer than a display frame even the shortest wait must be. Waits are the left eye's: the right eye's
  // picture is ready some 3 ms later and must still be in time a display frame earlier.
  static constexpr double kMarginMs = 5;
  static constexpr int64_t kEveryMs = 10000;   // a picture left out is one shown twice: rarely, whatever the network does

  // With each statistics message: whether to leave out a picture now.
  bool OnStats(double slack_min_ms, double period_ms, int64_t now_ms) {
    if (slack_min_ms < period_ms + kMarginMs || (last_ms_ && now_ms - last_ms_ < kEveryMs)) return false;
    last_ms_ = now_ms;
    return true;
  }

 private:
  int64_t last_ms_ = 0;
};

constexpr int kMaxControllerPredictionMs = 50;   // the user's setting, either way (engine.js CONTROLLER_PREDICTION_MAX)

// Moves a controller to where it will be in `seconds`. The headset app predicts the head for the picture's whole way to
// the display, but sends the controllers as they are at its next frame, with their velocities.
// Below 0 it takes back what SteamVR adds by itself, noise included, so nothing is held back then.
inline void PredictController(nlp::ControllerState& c, float seconds) {
  using namespace DirectX;
  if ((c.flags & 6) != 6) return;   // no pose, or no velocity
  const auto load3 = [](const float* v) { return XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(v)); };
  const XMVECTOR velocity = load3(c.linear_velocity), turn = load3(c.angular_velocity);
  // The velocities of a controller held still are noise, which would make it tremble: followed gradually above that.
  const auto moving = [seconds](float speed, float noise) {
    return seconds < 0 ? 1.0f : std::clamp(speed / noise - 1, 0.0f, 1.0f);
  };
  const float rate = XMVectorGetX(XMVector3Length(turn));
  const float angle = rate * seconds * moving(rate, 0.1f);                                    // rad/s
  const float time = seconds * moving(XMVectorGetX(XMVector3Length(velocity)), 0.03f);   // m/s
  const XMVECTOR rotation = angle != 0 ? XMQuaternionRotationAxis(turn, angle) : XMQuaternionIdentity();
  const XMVECTOR grip = load3(c.pose + 4);
  for (float* pose : {c.pose, c.aim}) {   // the aim pose turns around the grip
    auto* q = reinterpret_cast<XMFLOAT4*>(pose);
    const XMVECTOR arm = XMVectorSubtract(load3(pose + 4), grip);
    XMStoreFloat3(reinterpret_cast<XMFLOAT3*>(pose + 4),
                  XMVectorAdd(XMVectorAdd(grip, XMVector3Rotate(arm, rotation)), XMVectorScale(velocity, time)));
    XMStoreFloat4(q, XMQuaternionNormalize(XMQuaternionMultiply(XMLoadFloat4(q), rotation)));
  }
}

// Moves a PICO controller's grip pose to where a Touch controller's would be. The runtime tells games they have Touch
// controllers, and they place the hands from there; PICO's grip pose sits 3 cm above the handle, so hands turned around
// a point beside the player's own. In the controller's axes: ALVR's correction for PICO (-1, -3.5, 0 cm, 6 degrees
// about y, -6 about x: also GripToTouchPose's), without the one it makes for Quest (-0.5, -0.5, 0 cm, -15 about x).
inline void PicoGripToTouch(nlp::ControllerState& c, bool right) {
  using namespace DirectX;
  if (!(c.flags & 2)) return;
  const float mirror = right ? -1.0f : 1.0f;
  auto* q = reinterpret_cast<XMFLOAT4*>(c.pose);
  auto* p = reinterpret_cast<XMFLOAT3*>(c.pose + 4);
  auto* velocity = reinterpret_cast<XMFLOAT3*>(c.linear_velocity);
  const XMVECTOR pose = XMLoadFloat4(q), turn = XMLoadFloat3(reinterpret_cast<const XMFLOAT3*>(c.angular_velocity));
  const XMVECTOR moved = XMVector3Rotate(XMVectorSet(-0.0049f * mirror, -0.0301f, 0.0003f, 0), pose);
  const XMVECTOR turned = XMQuaternionMultiply(XMQuaternionRotationRollPitchYaw(XMConvertToRadians(9), 0, 0),
                                               XMQuaternionRotationRollPitchYaw(0, XMConvertToRadians(6 * mirror), 0));
  XMStoreFloat3(p, XMVectorAdd(XMLoadFloat3(p), moved));
  XMStoreFloat4(q, XMQuaternionNormalize(XMQuaternionMultiply(turned, pose)));
  XMStoreFloat3(velocity, XMVectorAdd(XMLoadFloat3(velocity), XMVector3Cross(turn, moved)));
}

}  // namespace newlink
