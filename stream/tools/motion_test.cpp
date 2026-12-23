// Checks the velocities the headset app gives VIVE controllers (stream/headset/src/motion.h).
#include "../headset/src/motion.h"

#include <cstdio>
#include <initializer_list>

static int failed = 0;
static void Near(const char* what, float got, float want, float tol) {
  const bool ok = std::fabs(got - want) <= tol;
  std::printf("%s %s: %.4f, expected %.4f\n", ok ? "ok  " : "FAIL", what, got, want);
  failed += !ok;
}

// A controller moving at 1.5 m/s along x and turning at 4 rad/s about y.
static XrPosef At(XrTime t) {
  const float s = float(t) * 1e-9f, half = 2.0f * s;
  return {{0, std::sin(half), 0, std::cos(half)}, {1.5f * s, 1, 0}};
}

int main() {
  constexpr XrTime kFrame = 11'111'111, kStart = 1'000'000'000;
  // A runtime that never predicts further than 15 ms, asked for a display time 30 ms away.
  constexpr XrTime kCap = 15'000'000, kDisplay = 30'000'000;
  auto locate = [&](XrTime now, XrTime wanted) { return At(wanted < now + kCap ? wanted : now + kCap); };
  float lin[3] = {}, ang[3] = {};

  // What the app did before: the pose 10 ms after the display time. The controller seems still.
  TurnRate(locate(kStart, kStart + kDisplay), locate(kStart, kStart + kDisplay + 10'000'000), 0.01f, lin, ang);
  Near("pose asked for later, linear", lin[0], 0, 1e-3f);

  PoseMotion m;
  if (m.Update(kStart + kDisplay, locate(kStart, kStart + kDisplay), lin, ang)) { std::puts("FAIL first pose"); failed++; }
  XrTime now = kStart;
  for (int skipped : {1, 1, 3}) {   // frames 1, 1 and 3 periods apart
    now += skipped * kFrame;
    if (!m.Update(now + kDisplay, locate(now, now + kDisplay), lin, ang)) { std::puts("FAIL no velocity"); failed++; }
    Near("frame to frame, linear", lin[0], 1.5f, 0.01f);
    Near("frame to frame, angular", ang[1], 4.0f, 0.02f);
  }
  if (m.Update(now + kDisplay, locate(now, now + kDisplay), lin, ang)) { std::puts("FAIL same time twice"); failed++; }
  now += 500'000'000;
  if (m.Update(now + kDisplay, locate(now, now + kDisplay), lin, ang)) { std::puts("FAIL after a gap"); failed++; }
  return failed ? 1 : 0;
}
