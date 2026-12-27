// Space warp: where a point of the current picture was in the previous one, once the head's turn between the two is
// taken into account. No OpenGL or OpenXR here, so that stream/tools/space_warp_test.cpp can check it on the PC.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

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

// The pictures NewLink makes itself: how much of one frame's motion to add when a picture has been shown for `shown_for`
// display frames and the PC sends one for `every` of them. Never further than the next picture's place: when that one is
// late, the picture stays there.
inline float Ahead(int shown_for, int every) {
  return every <= 0 ? 0.0f : std::clamp(float(shown_for) / float(every), 0.0f, 1.0f);
}

// NewLink's own warp: how many frames to make after each picture (0: none) and when to go to the next picture, while the
// PC changes its rate and pictures come a little early or late. Times in display frames.
class Pace {
 public:
  // Every display frame: what the PC asked for. True while there may be frames to make, a little longer than asked: the PC
  // takes a moment to send at its new rate.
  bool Ask(int steps, int64_t now_ns) {
    if (steps != asked_) {
      asked_ = steps;
      asked_ns_ = now_ns;
    }
    return asked_ || steps_;
  }
  // Display frames from a picture to the next.
  int every() const { return steps_ + 1; }

  // The next picture is there, the current one has been shown for `shown_for`. True: it came early, keep the current one
  // for one more frame instead of playing two too fast. Not for a picture that makes up for a late one, nor when they all
  // come early (this would only add delay) or `more` wait behind it.
  bool Hold(int shown_for, bool more) {
    if (!steps_ || steps_ != asked_ || more || held_ || run_ >= kRun || shown_for + late_ >= every()) return false;
    return held_ = true;
  }

  // A new picture is shown: `apart` from the last one by their poses (0: not known), which was shown for `shown_for`.
  void Shown(float apart, int shown_for, int64_t now_ns) {
    late_ = std::clamp(shown_for + late_ - every(), 0, steps_);
    run_ = held_ || late_ ? run_ + 1 : 0;
    held_ = false;
    if (late_ && run_ >= kRun) late_ = run_ = 0;   // no longer late: the new normal
    // The number of frames follows the pictures, between the old one and the one asked for: motion measured between two
    // pictures is only right for that spacing.
    int steps = steps_;
    if (now_ns - asked_ns_ > kSettleNs) steps = asked_;
    else if (apart > 0) steps = std::clamp(int(std::lround(std::min(apart, 100.0f))) - 1, std::min(steps_, asked_), std::max(steps_, asked_));
    if (steps != steps_) late_ = run_ = 0;
    steps_ = steps;
  }

 private:
  static constexpr int kRun = 4;                       // pictures in a row, all early or all late
  static constexpr int64_t kSettleNs = 500'000'000;   // the PC's rate has changed by then, or its game is slow
  int asked_ = 0, steps_ = 0;
  int64_t asked_ns_ = 0;
  int late_ = 0;        // how late the picture shown was
  int run_ = 0;
  bool held_ = false;   // the next picture has already waited
};

}  // namespace nlw
