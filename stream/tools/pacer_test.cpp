// pacer_test: checks when the vsync follows the headset (src/frame_pacer.h, GameKeepsUp): while the game presents
// nearly every vsync, not while it runs far below the refresh rate, with a margin so that it does not flip every second.
// Also where the offset settles (OnStats), and that it holds still on a steady clock; which Presents bring a new game
// picture, and what SteamVR is told about late frames (src/frame_report.h).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../src/frame_pacer.h"
#include "../src/frame_report.h"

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
static double SettledSlack(FramePacer& p, int64_t period_ns, double slack0) {
  const double start = p.offset_ns() / 1e6;
  auto slack = [&] { return slack0 - (p.offset_ns() / 1e6 - start); };
  for (int i = 0; i < 120; i++) p.OnStats(slack(), 90, period_ns);
  return slack();
}

// SteamVR presenting 90 times a second with a game at `fps`, the head moving or not: new pictures counted in a second.
// `gathered`: the headset's messages come two by two, as Wi-Fi can make them.
static int CountPictures(double fps, bool moving, bool gathered = false) {
  struct Sample { float q[4], p[3]; int64_t arrived_ns; };
  std::vector<Sample> sent;
  static const int textures[3] = {};
  GamePictures g;
  float pose[7] = {0, 0, 0, 1}, head[7] = {0, 0, 0, 1};
  size_t drawn = 0;   // sample of the game's picture
  int texture = 0, counted = 0;
  double owed = 1;   // a first picture at once
  for (int i = 0; i < 90; i++) {
    if (moving && !(gathered && i % 2)) head[4] += 0.0001f;
    // Up to a millisecond before the game reads it, never the same.
    if (!(gathered && i % 2)) sent.push_back({{head[0], head[1], head[2], head[3]}, {head[4], head[5], head[6]}, i * kPeriod + 1000000 - (i * 7 % 10) * 100000});
    if (owed >= 1) { owed -= 1; std::memcpy(pose, head, sizeof pose); texture = (texture + 1) % 3; drawn = sent.size() - 1; }
    counted += g.IsNew(pose, &textures[texture], [&] {
      return PoseHeldFor(sent.size(), drawn, i * kPeriod + 2000000, kPeriod, [&](size_t k) -> const Sample& { return sent[k]; });
    });
    owed += fps / 90;
  }
  return counted;
}

static bool Is(const FrameReport& r, uint32_t dropped, uint32_t reasons) { return r.dropped == dropped && r.reasons == reasons; }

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
  still.SetFollowing(false);
  SettledSlack(still, kPeriod, 9);
  Check(still.offset_ns() == 0, "steady clock: the offset stays where it is");
  Check(std::fabs(p.game_fps() - 89) < 1.5, "the game's own rate is given");
  Check(CountPictures(90, true) == 90, "every picture of a game at 90 fps is new");
  Check(CountPictures(90, true, true) == 90, "the same when the headset's poses come two by two");
  Check(std::abs(CountPictures(30, true) - 30) <= 1, "menu open over a game at 30 fps: its own pictures only");
  Check(std::abs(CountPictures(30, false) - 30) <= 1, "the same with the headset lying still");
  Check(CountPictures(0, true) == 1, "a game that stopped: no new picture");

  Check(LateReason(24, 13, 11.1) == kReasonGpu, "13 ms of GPU work at 90 Hz: the GPU");
  Check(LateReason(24, 7, 11.1) == kReasonCpu, "a 24 ms cycle with 7 ms of GPU work: the CPU");
  Check(LateReason(5, 6, 11.1) == 0, "a game with time to spare: no reason");
  Check(Is(ReportFrame(2, Presented::kShown, true, kReasonCpu), 0, kReasonCpu), "slow game: reprojected, not dropped");
  Check(Is(ReportFrame(0, Presented::kShown, true, kReasonCpu), 0, 0), "a picture on time: neither");
  Check(Is(ReportFrame(0, Presented::kShown, false, kReasonCpu), 0, kReasonCpu), "the same picture again (menu open): reprojected");
  Check(Is(ReportFrame(1, Presented::kShown, true, 0), 1, 0), "late without a known reason: stays dropped");
  Check(Is(ReportFrame(1, Presented::kHeld, true, kReasonCpu), 1, 0), "late with NewLink holding SteamVR: stays dropped");
  Check(Is(ReportFrame(0, Presented::kLost, true, kReasonCpu), 1, 0), "a picture NewLink left out: dropped");
  Check(Is(ReportFrame(3, Presented::kNoHeadset, true, kReasonCpu), 3, 0), "no headset: nothing reprojects");
  std::printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
