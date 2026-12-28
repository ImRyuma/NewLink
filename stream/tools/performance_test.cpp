// performance_test: checks what the headset's performance overlay is given (headset/src/performance.h).
#include <cstdio>

#include "../headset/src/performance.h"

int main() {
  bool ok = true;
  auto check = [&](bool good, const char* what) {
    std::printf("%s  %s\n", good ? "ok  " : "FAIL", what);
    ok = ok && good;
  };
  perf::Latency l = perf::Split(50, 3, 4, 6, 20);
  check(l.total == 50 && l.game == 17, "what is left of the latency is the game and SteamVR");
  l = perf::Split(20, 5, 5, 6, 20);
  check(l.game == 0, "never below zero when the parts, averaged apart, add up to more");

  perf::History h;
  perf::Sample s;
  for (int i = 0; i < 75; i++) {
    s.fps = float(i);
    h.Add(s);
  }
  check(h.samples().size() == 60 && h.samples().front().fps == 15 && h.samples().back().fps == 74, "the last minute is kept");
  const unsigned before = h.count();
  h.Clear();
  check(h.samples().empty() && h.count() != before, "a new stream starts from nothing, and is redrawn");
  std::printf(ok ? "all passed\n" : "FAILED\n");
  return ok ? 0 : 1;
}
