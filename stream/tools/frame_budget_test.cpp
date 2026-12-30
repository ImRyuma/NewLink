// frame_budget_test: checks how the bitrate is shared when the game is slower than the display (driver/frame_budget.h),
// with a headset whose decode time grows with the pictures. No GPU needed.
#include <cmath>
#include <cstdio>

#include "../driver/frame_budget.h"

using namespace newlink;

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static int64_t now = 1'000'000'000;
static float longest;   // decode time seen during the last Play

// `ms(share)`: the headset's decode time.
template <typename F>
static void Play(FrameBudget& b, double fps, double seconds, F ms) {
  double told = 0;
  longest = 0;
  for (int i = 0; i < int(seconds * fps); i++) {
    now += int64_t(1e9 / fps);
    b.OnPicture(now, 90);
    if ((told += 1 / fps) < 1) continue;
    told = 0;
    longest = std::fmax(longest, float(ms(b.share(75000))));
    b.OnDecode(float(ms(b.share(75000))), now);
  }
}

int main() {
  const auto fast = [](float) { return 8.0f; };
  const auto real = [](float s) { return 8.0f * (s > 1.5f ? 1 + 4 * (s - 1.5f) : 1.0f); };   // too much at 1.5 times
  {
    FrameBudget b;
    Play(b, 90, 30, fast);
    Check(b.share(75000) == 1.0f, "a game at the display's rate changes nothing");
    Play(b, 45, 30, fast);
    Check(std::fabs(b.share(75000) - 2) < 0.06f, "half the pictures: twice the bits each");
    Play(b, 90, 0.2, fast);
    Check(b.share(75000) < 1.06f, "back at full rate: at once the plain size");
    Play(b, 20, 60, fast);
    Check(b.share(75000) <= FrameBudget::kMost && b.share(75000) > 2.9f, "a very slow game: three times at most");
    Check(std::fabs(b.share(150000) / b.share(75000) - 0.63f) < 0.05f, "a high bitrate: no more than the headset decodes in all");
    b.Reset();
    Check(b.share(75000) == 1.0f, "another headset starts from the plain size");
  }
  {
    FrameBudget b;
    Play(b, 45, 120, real);
    Check(b.share(75000) > 1.3f && b.share(75000) < 1.85f, "a decoder that falls behind keeps the pictures smaller");
    Check(longest < 20, "  and never gets far behind");
  }
  {
    FrameBudget b;
    Play(b, 45, 60, [](float) { return 15.0f; });
    Check(b.share(75000) == 1.0f, "a headset already slow gets the plain size");
    now += 5'000'000'000;
    b.OnPicture(now, 90);
    Check(b.share(75000) == 1.0f, "a pause of the game is not a slow game");
  }
  std::printf(failures ? "%d failure(s)\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
