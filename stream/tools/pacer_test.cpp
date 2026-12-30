// pacer_test: checks when the vsync follows the headset (src/frame_pacer.h, GameKeepsUp): while the game presents
// nearly every vsync, not while it runs far below the refresh rate, with a margin so that it does not flip every second.
// Also where the offset settles (OnStats), and that it holds still on a steady clock.
#include <cmath>
#include <cstdio>

#include "../src/frame_pacer.h"

using namespace newlink;

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

constexpr int64_t kPeriod = 1000000000 / 90;

// Runs `seconds` of 90 Hz vsyncs with the game presenting `fps` pictures per second; returns the last answer.
static bool Run(FramePacer& p, uint64_t& presents, int64_t& now, double fps, double seconds) {
  bool keeps_up = true;
  double owed = 0;
  for (int i = 0; i < int(seconds * 90); i++) {
    now += kPeriod;
    owed += fps / 90;
    while (owed >= 1) { presents++; owed -= 1; }
    keeps_up = p.GameKeepsUp(presents, now, kPeriod);
  }
  return keeps_up;
}

// A headset whose slack is `slack0` at offset 0 and shrinks as the PC starts later, over two minutes of statistics.
static double SettledSlack(FramePacer& p, int64_t period_ns, double slack0, uint32_t buffer = 1) {
  const double start = p.offset_ns() / 1e6;
  auto slack = [&] { return slack0 - (p.offset_ns() / 1e6 - start); };
  for (int i = 0; i < 120; i++) p.OnStats(slack(), 90, period_ns, buffer);
  return slack();
}

int main() {
  FramePacer p;
  uint64_t presents = 0;
  int64_t now = 0;
  Check(Run(p, presents, now, 90, 3), "a game at 90 fps: the headset is followed");
  Check(!Run(p, presents, now, 26, 3), "a game at 26 fps (heavy world): steady clock");
  Check(!Run(p, presents, now, 82, 3), "a game at 82 fps: still the steady clock (margin)");
  Check(Run(p, presents, now, 89, 3), "back to 89 fps: the headset is followed again");
  Check(Run(p, presents, now, 80, 0.5), "a short dip within the second: no change yet");
  FramePacer s90, s120, still;
  Check(std::fabs(SettledSlack(s90, kPeriod, 9) - 5.55) < 0.8, "90 Hz: the slack settles near half a frame");
  Check(std::fabs(SettledSlack(s120, 1000000000 / 120, 7) - 4.17) < 0.8, "120 Hz: the same");
  FramePacer full, two, one;
  Check(std::fabs(SettledSlack(full, kPeriod, 30, 3) - (5.55 + 22.22)) < 0.8, "a buffer of 3: the two pictures waiting are kept");
  Check(std::fabs(SettledSlack(two, kPeriod, 16, 2) - (5.55 + 11.11)) < 0.8, "a buffer of 2: one is kept");
  Check(std::fabs(SettledSlack(one, kPeriod, 16) - 5.55) < 0.8, "a buffer of 1: the same slack is taken back");
  still.SetFollowing(false);
  SettledSlack(still, kPeriod, 9);
  Check(still.offset_ns() == 0, "steady clock: the offset stays where it is");
  std::printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
