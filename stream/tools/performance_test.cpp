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
  perf::Log log;
  check(log.Csv().empty(), "no measures, no file");
  const auto commas = [](const std::string& line) { return std::count(line.begin(), line.end(), ','); };
  s = {};
  s.fps = 89.5f;
  s.latency = perf::Split(50, 3, 4, 6, 20);
  log.Add(s, 1766966400);
  s.pc = true;
  log.Add(s, 1766966401);
  const std::string csv = log.Csv(), columns = csv.substr(0, csv.find('\n')), rest = csv.substr(columns.size() + 1);
  const std::string first = rest.substr(0, rest.find('\n')), second = rest.substr(first.size() + 1);
  check(commas(first) == commas(columns) && commas(second) == commas(columns), "as many values as columns");
  check(first.find("2025-12-29T00:00:00Z,89.5,") == 0 && first.find(",50.0,,,,6.0,20.0,") != std::string::npos,
        "the PC's values are left empty when it does not give them");
  check(second.find(",50.0,17.0,3.0,4.0,6.0,20.0,") != std::string::npos, "and there when it does");
  for (int i = 0; i < 12000; i++) log.Add(s, 1766966402 + i);
  const std::string full = log.Csv();
  check(full.size() < perf::Log::kKept + (64 << 10) && full.find("\n20") == std::string(perf::Log::kColumns).size() - 1 &&
            full.find("2025-12-29T03:20:01Z") != std::string::npos,
        "the oldest lines go, whole ones, and the last one stays");
  std::printf(ok ? "all passed\n" : "FAILED\n");
  return ok ? 0 : 1;
}
