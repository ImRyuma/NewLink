// pacer_test: checks when the vsync follows the headset (src/frame_pacer.h, GameKeepsUp): while the game presents
// nearly every vsync, not while it runs far below the refresh rate, with a margin so that it does not flip every second.
// And that the clock locks on the display's frames at the full rate, a half and a third (Next; in real time, 9 s).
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

// A headset at 90 Hz that makes `made` frames after each picture, its frames heard 0 to 0.4 ms late: whether the PC's
// clock, started 4 ms off, locks within 2 s, then stays on the display's phase for a second.
static bool Locks(int made) {
  FramePacer p;
  const int64_t start = FramePacer::Now() + 10000000, period = kPeriod * (made + 1);
  int64_t next = start + 4000000;
  bool ok = true;
  for (int k = 0; k < 270; k++) {
    FramePacer::SleepUntil(start + k * kPeriod + (k * 7 % 5) * 100000);
    p.OnHeadsetFrame();
    if (k % (made + 1)) continue;
    next = p.Next(next, period, made);
    const int64_t late = (next - start) % kPeriod, off = std::min(late, kPeriod - late);
    if (k >= 180 && (!p.locked() || off > 1000000)) ok = false;
  }
  return ok;
}

int main() {
  Check(Locks(0), "full rate: locks on the headset's frames");
  Check(Locks(1), "half rate: locks on the display's frames");
  Check(Locks(2), "a third: the same");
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
