// space_warp_test: checks the space warp's motion vectors (headset/src/space_warp_math.h) against points placed in
// space and projected into two pictures: sign, scale, and a turning head taken out of the measure and put back.
#include <cmath>
#include <cstdio>

#include "../headset/src/space_warp_math.h"

using namespace nlw;

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

struct Vec2 { float x, y; };

// NDC of a direction d (base space) in a picture, written apart from the code under test: d turned by the inverse of q
// (d + 2w(u x d) + 2u x (u x d), u = -q.xyz), then the tangents.
static Vec2 Project(const PictureView& v, const float d[3]) {
  const float u[3] = {-v.q[0], -v.q[1], -v.q[2]}, w = v.q[3];
  const float c[3] = {u[1] * d[2] - u[2] * d[1], u[2] * d[0] - u[0] * d[2], u[0] * d[1] - u[1] * d[0]};
  const float cc[3] = {u[1] * c[2] - u[2] * c[1], u[2] * c[0] - u[0] * c[2], u[0] * c[1] - u[1] * c[0]};
  float r[3];
  for (int i = 0; i < 3; i++) r[i] = d[i] + 2 * w * c[i] + 2 * cc[i];
  const float tx = r[0] / -r[2], ty = r[1] / -r[2];
  return {2 * (tx - v.tan[0]) / (v.tan[1] - v.tan[0]) - 1, 2 * (ty - v.tan[3]) / (v.tan[2] - v.tan[3]) - 1};
}

static Vec2 Apply(const Mat3& m, Vec2 p) {
  const float x = m[0] * p.x + m[3] * p.y + m[6], y = m[1] * p.x + m[4] * p.y + m[7], z = m[2] * p.x + m[5] * p.y + m[8];
  return {x / z, y / z};
}

// kMotionFs of space_warp.cpp: `pixels` is the measured vector, from the current picture to the turned previous one.
static Vec2 Motion(const Mat3& before, Vec2 at, Vec2 pixels, float size, float scale) {
  const Vec2 was = Apply(before, {at.x + pixels.x / size * scale * 2, at.y + pixels.y / size * scale * 2});
  return {at.x - was.x, at.y - was.y};
}

static bool Near(Vec2 a, Vec2 b, float eps = 1e-4f) { return std::fabs(a.x - b.x) < eps && std::fabs(a.y - b.y) < eps; }

static PictureView Turned(float yaw, float pitch) {   // yaw (left > 0) then pitch (up > 0), radians
  const float sy = std::sin(yaw / 2), cy = std::cos(yaw / 2), sp = std::sin(pitch / 2), cp = std::cos(pitch / 2);
  PictureView v;
  const float q[4] = {cy * sp, sy * cp, -sy * sp, cy * cp}, t[4] = {-1.38f, 0.84f, 0.97f, -1.11f};   // a left eye's
  for (int i = 0; i < 4; i++) { v.q[i] = q[i]; v.tan[i] = t[i]; }
  return v;
}

int main() {
  constexpr float kSize = 1024;
  const PictureView still = Turned(0.3f, -0.2f);
  Check(Near(Apply(PreviousFromCurrent(still, still), {0.4f, -0.7f}), {0.4f, -0.7f}), "a still head changes nothing");

  // An object that went right and up by 20 and 10 pixels: found 20 to the left and 10 below in the previous picture.
  const Vec2 m = Motion(PreviousFromCurrent(still, still), {0, 0}, {-20, -10}, kSize, 1);
  Check(Near(m, {40 / kSize, 20 / kSize}), "right and up is positive, in NDC (the picture is 2 wide)");

  // The head turns left: what stays in place moves right in the picture, with nothing measured once turned back.
  const PictureView before = Turned(0.30f, -0.20f), now = Turned(0.35f, -0.23f);
  const Mat3 turn = PreviousFromCurrent(now, before);
  Check(Motion(turn, {0, 0}, {0, 0}, kSize, 1).x > 0, "head to the left: the picture goes right");
  bool fixed = true, moving = true;
  for (float x = -0.8f; x <= 0.8f; x += 0.4f)
    for (float y = -0.8f; y <= 0.8f; y += 0.4f) {
      const float a[3] = {x - 0.4f, y - 0.2f, -1}, b[3] = {a[0] + 0.05f, a[1] - 0.03f, -1.02f};   // from a to b
      const Vec2 a_was = Project(before, a), a_now = Project(now, a), b_now = Project(now, b);
      fixed = fixed && Near(Motion(turn, a_now, {0, 0}, kSize, 1), {a_now.x - a_was.x, a_now.y - a_was.y});
      // In the previous picture turned to the current pose, the object is where the current eye would see a.
      const Vec2 pixels = {(a_now.x - b_now.x) / 2 * kSize, (a_now.y - b_now.y) / 2 * kSize};
      moving = moving && Near(Motion(turn, b_now, pixels, kSize, 1), {b_now.x - a_was.x, b_now.y - a_was.y});
    }
  Check(fixed, "a fixed point: exactly the head's turn");
  Check(moving, "a moving point under a turning head: current minus previous position");

  Check(MotionScale(22'000'000, 22'222'222) == 1 && MotionScale(0, 22'222'222) == 1, "one frame apart, or unknown: whole motion");
  Check(std::fabs(MotionScale(44'444'444, 22'222'222) - 0.5f) < 1e-6f, "two frames apart: half of the motion");
  Check(Ahead(0) == 0 && Ahead(1) == 0.5f && Ahead(2) == 1 && Ahead(9) == 1, "a new picture is not moved, a late one no further than one frame");
  std::printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
