// What the performance overlay shows (Panel::PaintPerformance): one Sample per second, the last minute kept for its graphs.
#pragma once
#include <algorithm>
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

}  // namespace perf
