// auto_warp_test: the automatic space warp (src/auto_warp.h) against simulated games on a 90 Hz headset.
#include <cstdio>
#include <cstdlib>
#include <functional>

#include "../src/auto_warp.h"

using namespace newlink;

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

// A game that needs `work` ms per frame, SteamVR at the rate the headset asks for, and a headset that answers after
// `answer_ms` with at most `can` made frames.
struct Sim {
  AutoWarp warp;
  int can = 2, answer_ms = 100;
  bool third = true, menu = false;   // menu: the compositor shows frames of its own between the game's
  int64_t now = 1000;
  int asked = 0, made = 0, changes = 0, highest = 0;
  int64_t asked_at = 0;
  bool jumped = false;   // from 0 to 2 or back in one go
  uint32_t index = 0;
  double next_frame = 1000, noise = 0;
  float last = 0;

  // work(t): ms per frame at t seconds from the start of this run; 0: no game, < 0: frozen.
  void Run(double seconds, const std::function<double(double)>& work) {
    const int64_t start = now, end = now + int64_t(seconds * 1000);
    highest = made;
    for (; now < end; now++) {
      const double rate = 1000.0 / 90 * (made + 1);
      while (next_frame <= now) {
        const double w = work(double(now - start) / 1000);
        noise = noise > 0.04 ? 0 : noise + 0.0011;   // two frames never take exactly the same time
        if (w < 0) { next_frame = double(now + 1); break; }
        last = w > 0 ? float(w * (1 + noise)) : 0.0f;
        warp.OnFrame({++index, last, float(w * 0.5)});
        if (menu) warp.OnFrame({++index, last, float(w * 0.5)});
        next_frame += w > 0 ? std::max(rate, w * (1 + noise) + 1) : rate;
      }
      if (now % 250 == 0) {
        const int want = warp.Update(now, rate, made, third);
        if (std::abs(want - asked) > 1 && made == asked) jumped = true;
        if (want != asked) { asked = want; asked_at = now; changes++; }
      }
      if (now - asked_at >= answer_ms) made = std::min(asked, can);
      highest = std::max(highest, made);
    }
  }
  void Fps(double seconds, double fps) { Run(seconds, [=](double) { return fps > 0 ? 1000 / fps - 1.3 : 0; }); }
};

int main() {
  {
    Sim s;
    s.Fps(120, 180);
    Check(s.changes == 0, "a light game at 90 fps: nothing made");
    s.Run(120, [](double) { return 9.8; });
    Check(s.changes == 0, "a game that just holds 90: nothing made");
  }
  for (double fps : {60.0, 70.0}) {
    Sim s;
    s.Fps(12, fps);
    Check(s.made == 1, "60 to 70 fps: half within 12 s");
    s.Fps(300, fps);
    Check(s.made == 1 && s.changes == 1, "  and it stays there");
  }
  {
    Sim s;
    s.Fps(24, 38);
    Check(s.made == 2 && s.changes == 2, "38 fps: half, which does not hold, then a third within 24 s");
    s.Fps(300, 38);
    Check(s.changes == 2, "  and no step to a half it cannot hold");
    s.Fps(60, 25);
    Check(s.made == 2 && s.changes == 2, "25 fps: a third is the most");
    s.Fps(20, 200);
    Check(s.made == 1, "the game has room again: half first");
    s.Fps(20, 200);
    Check(s.made == 0 && s.changes == 4, "  then every frame");
    s.Fps(40, 25);
    s.Fps(11, 0);
    Check(s.made == 1, "closed at a third: half first");
    s.Fps(5, 0);
    Check(s.made == 0 && !s.jumped, "  then nothing made, never two steps at once");
  }
  {
    Sim s;
    s.Fps(12, 60);
    s.Fps(60, 30);
    Check(s.made == 2, "half does not hold any more: a third");
  }
  {
    Sim s;
    s.third = false;
    s.Fps(300, 25);
    Check(s.made == 1 && s.changes == 1, "a headset without the third: half is the most");
  }
  {
    Sim s;
    s.Run(600, [](double t) { return int(t) % 2 ? 9.5 : 11.5; });
    Check(s.changes == 0, "one second just under 90, one just over: no change");
    s.Run(600, [](double t) { return int(t / 20) % 2 ? 7.5 : 13.0; });
    std::printf("      20 s light, 20 s heavy, for 10 minutes: %d changes\n", s.changes);
    Check(s.changes <= 12, "a game that keeps going from light to heavy: fewer and fewer changes");
  }
  {
    // The case the longer wait is for: held at half the game looks light, at the full rate it is not.
    Sim s;
    s.Run(300, [&](double) { return s.made ? 7.0 : 14.0; });
    const int before = s.changes;
    s.Run(600, [&](double) { return s.made ? 7.0 : 14.0; });
    std::printf("      light only when held at half: %d changes in 5 minutes, then %d in 10\n", before, s.changes - before);
    Check(s.changes - before <= 8, "a step up that has to be taken back is tried less and less");
  }
  {
    Sim s;
    s.Run(120, [](double t) { return int(t) % 30 == 10 ? 150.0 : 6.0; });
    Check(s.changes == 0, "a hitch now and then: no change");
    s.Run(40, [](double t) { return t > 5 && t < 9 ? 40.0 : 6.0; });
    Check(s.changes == 0, "4 s of loading: no change");
    s.Run(60, [](double t) { return t > 5 && t < 12 ? -1.0 : 6.0; });
    Check(s.changes == 0, "a 7 s freeze: no change");
  }
  {
    Sim s;
    s.Fps(60, 0);
    Check(s.changes == 0, "no game, the compositor at 90: nothing made");
    s.Fps(12, 50);
    Check(s.made == 1, "a slow game starts: half");
    s.Run(5, [](double) { return -1.0; });
    Check(s.made == 1, "it freezes: no change");
    s.Fps(15, 0);
    Check(s.made == 0, "it closes: nothing made");
  }
  {
    Sim s;
    s.menu = true;
    s.Fps(12, 40);
    Check(s.made >= 1, "the menu's own frames do not hide a slow game");
  }
  {
    Sim s;
    s.can = 0;
    s.Fps(280, 60);
    Check(s.asked == 0 && s.changes == 2, "a headset that never answers: asked once, then left alone");
    s.Fps(600, 60);
    Check(s.changes <= 6, "  and asked again only every five minutes");
  }
  {
    Sim s;
    s.can = 1;
    s.Fps(200, 25);
    Check(s.made == 1 && s.asked == 1 && s.changes == 3, "asked for a third, the headset only does half: half kept");
  }
  {
    Sim s;
    s.answer_ms = 3500;
    s.Fps(120, 60);
    Check(s.made == 1 && s.changes == 1, "a slow answer is waited for");
    s.can = 0;
    s.Fps(2, 60);
    s.can = 1;
    s.Fps(20, 60);
    Check(s.made == 1 && s.changes == 1, "the headset stops for 2 s (its decoder restarts): nothing changes");
  }
  {
    Sim s;
    s.Fps(30, 60);
    s.now += 3600000;   // the PC slept
    s.next_frame = double(s.now);
    s.Fps(30, 60);
    Check(s.made == 1 && s.changes == 1, "after sleep: goes on");
    s.index = 0;
    s.Fps(30, 200);
    Check(s.made == 0, "the compositor restarted (frame index from 0): still followed");
  }
  std::printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
