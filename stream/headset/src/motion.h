// Velocities worked out from poses, for headsets whose runtime gives none that can be used (HTC VIVE).
#pragma once
#include <openxr/openxr.h>

#include <cmath>

// Velocities of a motion from `from` to `to` in `dt` seconds: linear, and the turn in the base space
// (to * inverse(from)) as an axis scaled by its rate in radians per second.
inline void TurnRate(const XrPosef& from, const XrPosef& to, float dt, float linear[3], float angular[3]) {
  linear[0] = (to.position.x - from.position.x) / dt;
  linear[1] = (to.position.y - from.position.y) / dt;
  linear[2] = (to.position.z - from.position.z) / dt;
  const XrQuaternionf& a = to.orientation;
  const XrQuaternionf b{-from.orientation.x, -from.orientation.y, -from.orientation.z, from.orientation.w};
  float d[4] = {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
  if (d[3] < 0) for (float& x : d) x = -x;   // the short way round
  const float sin_half = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  const float angle = 2.0f * std::atan2(sin_half, d[3]);
  const float k = sin_half > 1e-6f ? angle / sin_half / dt : 2.0f / dt;
  for (int i = 0; i < 3; i++) angular[i] = d[i] * k;
}

// A controller's velocities from the poses it had at the last two frames. Not from a pose asked of the runtime for a
// later time: HTC's apparently does not predict that far (as for the head), so the controller seemed still and SteamVR
// showed it late.
struct PoseMotion {
  XrPosef last{};
  XrTime time = 0;   // of `last`, 0: none yet
  // False (velocities left as they are) on the first pose, or after a gap.
  bool Update(XrTime now, const XrPosef& pose, float linear[3], float angular[3]) {
    const XrTime dt = now - time;
    const bool known = time > 0 && dt > 0 && dt <= 100'000'000;
    if (known) TurnRate(last, pose, dt * 1e-9f, linear, angular);
    last = pose;
    time = now;
    return known;
  }
};
