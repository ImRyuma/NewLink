// space_warp_test: checks the space warp's motion vectors (headset/src/space_warp_math.h) against points placed in
// space and projected into two pictures: sign, scale, and a turning head taken out of the measure and put back.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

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

// Plays pictures as the headset does. Each was rendered at `at` and reaches the headset at `there` (display frames); the
// content moves by one per display frame. `asked`: kSpaceWarp at each display frame. Gives where the content is shown.
struct Sent { int at, there; };
struct Played { std::vector<float> place; std::vector<int> every, waited; };
template <class Asked>
static Played Play(const std::vector<Sent>& sent, int frames, Asked asked) {
  constexpr int64_t kDisplay = 11'111'111;
  Played out;
  Pace pace;
  int shown = -1, at = 0;
  float motion = 0;   // of the picture shown, for one frame of the PC
  for (int t = 0; t < frames; t++) {
    pace.Ask(asked(t), t * kDisplay);
    const size_t next = size_t(shown + 1);
    if (next < sent.size() && sent[next].there <= t &&
        !(shown >= 0 && pace.Hold(t - at, next + 1 < sent.size() && sent[next + 1].there <= t))) {
      const int apart = shown >= 0 ? sent[next].at - sent[size_t(shown)].at : 0;
      pace.Shown(float(apart), t - at, t * kDisplay);
      motion = float(apart) * MotionScale(apart * kDisplay, pace.every() * kDisplay);
      shown++;
      at = t;
      out.waited.push_back(t - sent[next].there);
    }
    out.place.push_back(shown < 0 ? 0 : float(sent[size_t(shown)].at) + motion * Ahead(t - at, pace.every()));
    out.every.push_back(pace.every());
  }
  return out;
}

static bool Steps(const Played& p, int from, int to, float least, float most) {   // how far the content goes per display frame
  for (int t = from; t < to; t++) {
    const float d = p.place[size_t(t)] - p.place[size_t(t - 1)];
    if (d < least - 1e-3f || d > most + 1e-3f) return false;
  }
  return true;
}

static void PaceTests() {
  const auto every = [](int n, int count, int start = 0) {
    std::vector<Sent> s;
    for (int i = 0; i < count; i++) s.push_back({start + i * n, start + i * n + 4});
    return s;
  };
  const auto always = [](int n) { return [n](int) { return n; }; };
  for (int n = 1; n <= 2; n++) {
    const Played p = Play(every(n + 1, 40), 40 * (n + 1), always(n));
    Check(Steps(p, 70, 40 * (n + 1), 1, 1), n == 1 ? "one made frame: even motion" : "two made frames: even motion");
  }
  // One picture a display frame early: it waits for its turn. One late: the next is back on time.
  std::vector<Sent> s = every(3, 60);
  s[30].there--;
  Check(Steps(Play(s, 180, always(2)), 70, 180, 1, 1), "an early picture waits for its turn");
  s = every(3, 60);
  s[30].there++;
  Played p = Play(s, 180, always(2));
  Check(Steps(p, 70, 180, 0, 2) && p.waited.back() == 0, "a late picture: no jump back, and no delay left behind");
  // All a frame earlier or later from then on: followed after a few pictures.
  for (int by : {-1, 1}) {
    s = every(3, 60);
    for (size_t i = 30; i < s.size(); i++) s[i].there += by;
    p = Play(s, 180, always(2));
    Check(Steps(p, 70, 180, 0, 2) && p.waited.back() == 0 && Steps(p, 130, 178, 1, 1),
          by < 0 ? "pictures come earlier for good: no delay added" : "pictures come later for good: even again");
  }
  // None comes any more: the last one goes to the next one's place and stays there.
  p = Play(every(3, 30), 130, always(2));
  Check(p.place.back() == 90 && Steps(p, 95, 130, 0, 0), "no new picture: held at the next one's place");
  // A game slower than asked.
  p = Play(every(6, 40), 240, always(2));
  Check(Steps(p, 70, 240, 0, 3) && *std::max_element(p.waited.begin(), p.waited.end()) == 0, "a slow game: its pictures are shown at once");

  // The PC changes its rate some time after it asks.
  const auto change = [&](int from, int to) {
    std::vector<Sent> c = every(from + 1, 120 / (from + 1));
    for (const Sent& x : every(to + 1, 120 / (to + 1), 120)) c.push_back(x);
    return Play(c, 220, [=](int t) { return t < 110 ? from : to; });
  };
  bool even = true, reached = true;
  for (int from = 0; from <= 2; from++)
    for (int to = 0; to <= 2; to++) {
      if (from == to) continue;
      p = change(from, to);
      // From none to two: the last picture at full rate only knows one display frame of motion, so one frame repeats.
      const float off = to - from == 2 ? 1.0f : 0.0f;
      even = even && Steps(p, 70, 220, 1 - off, 1 + off) && Steps(p, 130, 220, 1, 1);
      reached = reached && p.every[105] == from + 1 && p.every.back() == to + 1;
    }
  Check(even, "any change of rate: even motion through it, but for one frame from none to two");
  Check(reached, "any change of rate: the new number of frames is reached");
  p = Play(every(2, 200), 300, [](int t) { return t < 110 ? 1 : 0; });
  Check(p.every[120] == 2 && p.every.back() == 1, "turned off with a slow game: over after half a second");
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
  Check(Ahead(0, 2) == 0 && Ahead(1, 2) == 0.5f && Ahead(2, 2) == 1 && Ahead(9, 2) == 1, "a new picture is not moved, a late one no further than one frame");
  Check(Near({Ahead(1, 3), Ahead(2, 3)}, {1 / 3.0f, 2 / 3.0f}) && Ahead(3, 3) == 1 && Ahead(4, 3) == 1, "two made frames: a third and two thirds");
  Check(Ahead(1, 1) == 1 && Ahead(5, 0) == 0, "no made frame planned");
  PaceTests();
  std::printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
