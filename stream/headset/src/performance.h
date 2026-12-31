// What the performance overlay shows (Panel::PaintPerformance): one Sample per second, the last minute kept for its graphs.
#pragma once
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

namespace perf {

// Where the time between a head pose and its picture on the display goes, ms. The headset measures the whole, the reception,
// the decoding and the display; the PC gives its encoding and the network's delay. What is left is the game and SteamVR.
struct Latency {
  float total = 0, game = 0, encode = 0, network = 0, decode = 0, display = 0;
};

inline Latency Split(float total, float encode, float network, float decode, float display) {
  Latency l{total, 0, encode, network, decode, display};
  l.game = std::max(0.0f, total - encode - network - decode - display);
  return l;
}

struct Sample {
  float fps = 0, hz = 0, loop_hz = 0;   // new pictures shown, the display's rate, the app's own frames
  float mbps = 0;
  int lost = 0;                         // pictures decoded but never shown
  Latency latency;
  int battery = -1, temp_dc = -1;       // percent, tenths of a degree
  int wifi_mhz = 0, wifi_mbps = 0, wifi_dbm = 0;
  int width = 0;                        // pixels per eye
  bool hevc = false;
  // From the PC; an older one sends nothing (pc false).
  bool pc = false;
  float game_fps = 0, target_mbps = 0;
  std::string encoder;
};

class History {
 public:
  static constexpr size_t kSeconds = 60;
  void Add(const Sample& s) {
    if (samples_.size() == kSeconds) samples_.erase(samples_.begin());
    samples_.push_back(s);
    count_++;
  }
  void Clear() { samples_.clear(); count_++; }
  const std::vector<Sample>& samples() const { return samples_; }
  unsigned count() const { return count_; }   // changes with every Add
 private:
  std::vector<Sample> samples_;
  unsigned count_ = 0;
};

// The measures of the last two hours or so as CSV, one line a second, for the PC's support report (nlc::kLogRequest). In
// memory only: nothing is written to the headset's storage, and they go with the app.
class Log {
 public:
  static constexpr size_t kKept = 800 << 10;
  static constexpr const char* kColumns =
      "time_utc,fps,display_hz,app_hz,lost,latency_ms,game_steamvr_ms,encode_ms,network_ms,decode_ms,display_ms,"
      "mbps,target_mbps,game_fps,battery_pct,battery_c,wifi_mbps,wifi_dbm,width_px,codec\n";
  void Add(const Sample& s, time_t now) {
    char when[32], line[256], pc[3][16] = {}, target[16] = "", game[16] = "";
    tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &utc);
    if (s.pc) {   // left empty when the PC did not say
      const float v[3] = {s.latency.game, s.latency.encode, s.latency.network};
      for (int i = 0; i < 3; i++) std::snprintf(pc[i], sizeof pc[i], "%.1f", v[i]);
      std::snprintf(target, sizeof target, "%.0f", s.target_mbps);
      std::snprintf(game, sizeof game, "%.1f", s.game_fps);
    }
    std::snprintf(line, sizeof line, "%s,%.1f,%.0f,%.1f,%d,%.1f,%s,%s,%s,%.1f,%.1f,%.1f,%s,%s,%d,%.1f,%d,%d,%d,%s\n", when, s.fps,
                  s.hz, s.loop_hz, s.lost, s.latency.total, pc[0], pc[1], pc[2], s.latency.decode, s.latency.display, s.mbps,
                  target, game, s.battery, s.temp_dc / 10.0f, s.wifi_mbps, s.wifi_dbm, s.width, s.hevc ? "hevc" : "h264");
    std::lock_guard<std::mutex> l(mu_);
    lines_ += line;
    if (lines_.size() > kKept + (32 << 10)) lines_.erase(0, lines_.find('\n', lines_.size() - kKept) + 1);
  }
  std::string Csv() {   // "" when nothing was measured
    std::lock_guard<std::mutex> l(mu_);
    return lines_.empty() ? lines_ : kColumns + lines_;
  }
 private:
  std::mutex mu_;
  std::string lines_;
};

inline Log& SharedLog() {
  static Log log;
  return log;
}

}  // namespace perf
