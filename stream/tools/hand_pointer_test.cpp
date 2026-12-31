// Checks how a bare hand points and pinches in the headset app's menus (stream/headset/src/hand_pointer.h), and the size
// of the desktop's virtual screen (menu_settings.h).
#include "../headset/src/hand_pointer.h"
#include "../headset/src/menu_settings.h"

#include <cstdio>

static int failed = 0;
static void Near(const char* what, float got, float want, float tol) {
  const bool ok = std::fabs(got - want) <= tol;
  std::printf("%s %s: %.4f, expected %.4f\n", ok ? "ok  " : "FAIL", what, got, want);
  failed += !ok;
}

// -Z of an orientation.
static XrVector3f Forward(const XrQuaternionf& q) {
  return {-2 * (q.x * q.z + q.w * q.y), -2 * (q.y * q.z - q.w * q.x), 2 * (q.x * q.x + q.y * q.y) - 1};
}

int main() {
  // Head 1.6 m up at yaw 0, 90 degrees to the left and 180; the hand 45 cm away from the shoulder along a known ray.
  for (float yaw : {0.0f, 1.5707963f, 3.1415927f}) {
    for (bool right : {false, true}) {
      const XrPosef head{{0, std::sin(yaw / 2), 0, std::cos(yaw / 2)}, {1, 1.6f, 2}};
      const float s = std::sin(yaw), c = std::cos(yaw);
      auto world = [&](float x, float y, float z) { return XrVector3f{1 + x * c + z * s, 1.6f + y, 2 - x * s + z * c}; };
      // Shoulder (+-0.17, -0.20, 0.05) in the head's frame, ray ahead, slightly up and to the right.
      const float dx = 0.2f, dy = 0.1f, dz = -std::sqrt(1 - dx * dx - dy * dy), sx = right ? 0.17f : -0.17f;
      const float hx = sx + 0.45f * dx, hy = -0.20f + 0.45f * dy, hz = 0.05f + 0.45f * dz;
      XrVector3f j[XR_HAND_JOINT_COUNT_EXT] = {};
      j[XR_HAND_JOINT_THUMB_PROXIMAL_EXT] = world(hx - 0.02f, hy, hz);
      j[XR_HAND_JOINT_INDEX_PROXIMAL_EXT] = world(hx + 0.02f, hy, hz);
      j[XR_HAND_JOINT_THUMB_TIP_EXT] = world(hx, hy, hz - 0.05f);
      j[XR_HAND_JOINT_INDEX_TIP_EXT] = world(hx, hy + 0.07f, hz - 0.05f);
      HandPointer p = PointWithHand(head, j, right);
      const XrVector3f f = Forward(p.aim.orientation);
      Near("ray x", f.x, dx * c + dz * s, 1e-3f);
      Near("ray y", f.y, dy, 1e-3f);
      Near("ray z", f.z, -dx * s + dz * c, 1e-3f);
      Near("open hand", p.pinch, 0, 1e-6f);
      j[XR_HAND_JOINT_INDEX_TIP_EXT] = world(hx, hy + 0.012f, hz - 0.05f);
      Near("pinch", PointWithHand(head, j, right).pinch, 1, 1e-6f);
    }
  }
  // The overlay by the left hand: looking ahead, then to the right, at a hand 40 cm away and 30 cm lower.
  for (float yaw : {0.0f, -1.5707963f}) {
    const XrVector3f head{1, 1.6f, 2}, hand{1 - 0.4f * std::sin(yaw), 1.3f, 2 - 0.4f * std::cos(yaw)};
    const XrPosef o = OverlayByHand(head, hand);
    Near("overlay to the left x", o.position.x - hand.x, -0.15f * std::cos(yaw), 1e-4f);
    Near("overlay to the left z", o.position.z - hand.z, 0.15f * std::sin(yaw), 1e-4f);
    const XrVector3f f = Forward(o.orientation);   // away from the head
    const float dx = o.position.x - head.x, dy = o.position.y - head.y, dz = o.position.z - head.z;
    const float n = std::sqrt(dx * dx + dy * dy + dz * dz);
    Near("overlay faces the head", (f.x * dx + f.y * dy + f.z * dz) / n, 1, 1e-4f);
    const XrQuaternionf& q = o.orientation;
    Near("overlay level", 2 * (q.x * q.y + q.w * q.z), 0, 1e-4f);
  }
  const struct { int cm, w, h; float wide, high; } screens[] = {
      {220, 1920, 1080, 2.2f, 1.2375f}, {220, 1920, 1200, 2.2f, 1.375f}, {220, 1280, 1024, 2.2f, 1.76f},
      {220, 3440, 1440, 2.2f, 0.9209f}, {220, 480, 1920, 0.3094f, 1.2375f}, {400, 480, 1920, 0.5625f, 2.25f},
      {220, 1080, 1920, 0.6961f, 1.2375f}, {220, 0, 0, 2.2f, 1.2375f}};
  for (const auto& s : screens) {
    float w = 0, h = 0;
    DesktopMeters(s.cm, s.w, s.h, &w, &h);
    Near("screen width", w, s.wide, 1e-3f);
    Near("screen height", h, s.high, 1e-3f);
  }
  return failed ? 1 : 0;
}
