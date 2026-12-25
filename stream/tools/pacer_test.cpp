// pacer_test: checks when the vsync follows the headset (src/frame_pacer.h, GameKeepsUp): while the game presents
// nearly every vsync, not while it runs far below the refresh rate, with a margin so that it does not flip every second.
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

int main() {
  FramePacer p;
  uint64_t presents = 0;
  int64_t now = 0;
  Check(Run(p, presents, now, 90, 3), "a game at 90 fps: the headset is followed");
  Check(!Run(p, presents, now, 26, 3), "a game at 26 fps (heavy world): steady clock");
  Check(!Run(p, presents, now, 82, 3), "a game at 82 fps: still the steady clock (margin)");
  Check(Run(p, presents, now, 89, 3), "back to 89 fps: the headset is followed again");
  Check(Run(p, presents, now, 80, 0.5), "a short dip within the second: no change yet");
  std::printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
