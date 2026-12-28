// Space warp: where a point of the current picture was in the previous one, once the head's turn between the two is
// taken into account. No OpenGL or OpenXR here, so that stream/tools/space_warp_test.cpp can check it on the PC.
#pragma once
#include <array>

namespace nlw {

using Mat3 = std::array<float, 9>;   // column-major, as glUniformMatrix3fv takes it

// How a picture was rendered: orientation of the eye (x y z w, OpenXR axes) and tangents left, right, up, down of its
// field of view.
struct PictureView {
  float q[4] = {0, 0, 0, 1};
  float tan[4] = {-1, 1, 1, -1};
};

inline Mat3 Multiply(const Mat3& a, const Mat3& b) {
  Mat3 r{};
  for (int c = 0; c < 3; c++)
    for (int row = 0; row < 3; row++)
      for (int k = 0; k < 3; k++) r[c * 3 + row] += a[k * 3 + row] * b[c * 3 + k];
  return r;
}

inline Mat3 Rotation(const float q[4], bool inverse) {
  const float s = inverse ? -1.0f : 1.0f, x = q[0] * s, y = q[1] * s, z = q[2] * s, w = q[3];
  return {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y),
          2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x),
          2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
}

// p = m * (x, y, 1), with x, y in the current picture's NDC (-1..1, y up): p.xy / p.z is where the same direction lies
// in the previous picture's NDC; p.z <= 0: behind it. Only the turn counts (what a point at infinity does): the parallax
// of a moving head stays in the measured motion.
inline Mat3 PreviousFromCurrent(const PictureView& now, const PictureView& before) {
  const float w = (now.tan[1] - now.tan[0]) / 2, h = (now.tan[2] - now.tan[3]) / 2;
  const float cx = (now.tan[1] + now.tan[0]) / 2, cy = (now.tan[2] + now.tan[3]) / 2;
  const Mat3 direction = {w, 0, 0, 0, h, 0, cx, cy, -1};   // NDC to a direction seen from the current eye
  const float pw = (before.tan[1] - before.tan[0]) / 2, ph = (before.tan[2] - before.tan[3]) / 2;
  const float px = (before.tan[1] + before.tan[0]) / 2, py = (before.tan[2] + before.tan[3]) / 2;
  const Mat3 project = {1 / pw, 0, 0, 0, 1 / ph, 0, px / pw, py / ph, -1};   // the inverse, from the previous eye
  return Multiply(project, Multiply(Rotation(before.q, true), Multiply(Rotation(now.q, false), direction)));
}

// The part of the measured motion that belongs to one application frame: a game slower than that leaves more time
// between two pictures, and the runtime takes the vectors for one frame's motion.
inline float MotionScale(long long picture_ns, long long frame_ns) {
  return picture_ns > frame_ns && frame_ns > 0 ? float(double(frame_ns) / double(picture_ns)) : 1.0f;
}

// The pictures NewLink makes itself: how much of one frame's motion to add when a picture is shown again for the
// `repeats`-th time in a row (the PC sends one for two display frames). Never further than the next picture's place.
inline float Ahead(int repeats) { return repeats <= 0 ? 0.0f : repeats == 1 ? 0.5f : 1.0f; }

}  // namespace nlw
