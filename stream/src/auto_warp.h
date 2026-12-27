// Automatic space warp: how many frames the headset makes itself after each picture (kSpaceWarp), from how the game
// does. 0 while it holds the display's rate, 1 (90 -> 45) when it does not, 2 (90 -> 30) when half is out of reach too.
//
// - Down: from the game frames SteamVR counted. Fewer than kHeld of what it was asked, nearly every second for a while.
//   A freeze (no frame at all) says nothing about the rate and does not count.
// - Up: a game held at 45 makes 45 whatever it could do, so its work per frame decides: the slow frames (90th
//   percentile) must fit in the shorter period with room to spare, for kUpSeconds. A step up that had to be taken back
//   makes the next one wait twice as long.
// - One step at a time, 0 <-> 1 <-> 2: the headset shows uneven motion when it jumps between 0 and 2.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace newlink {

// One entry of SteamVR's frame timings (Compositor_FrameTiming).
struct GameFrame {
  uint32_t index = 0;     // m_nFrameIndex
  float interval_ms = 0;  // m_flClientFrameIntervalMs: the game's time from its poses to asking for the next ones. In a
                          // recorded session 4 to 5 ms at 90 fps, so without the wait. 0: no game, or it loads.
  float gpu_ms = 0;       // m_flTotalRenderGpuMs
};

class AutoWarp {
 public:
  static constexpr double kHeld = 0.9;             // share of the frames asked that counts as holding the rate
  static constexpr double kRoom = 0.8;             // share of the shorter period the work may take before going up
  static constexpr size_t kDownSeconds = 8;        // seconds looked at before going down,
  static constexpr size_t kDownShort = 7;          // and how many of them must fall short
  static constexpr int kUpSeconds = 10, kUpSecondsMax = 160;
  static constexpr int kIdleSeconds = 10;          // without a game frame: no game
  static constexpr int64_t kSettleMs = 3000;       // after a change: SteamVR and the game take the new rate
  static constexpr int64_t kAnswerMs = 5000;       // how long the headset may take to change its rate
  static constexpr int64_t kRetryMs = 300000;      // before asking again for what it did not do
  static constexpr int64_t kUndoneMs = 60000;      // going down this soon after going up: the step up was a mistake

  void OnFrame(const GameFrame& f) {
    if (f.index <= last_index_ && last_index_ - f.index < 1000) return;   // seen (far back: the compositor restarted)
    last_index_ = f.index;
    // The compositor's own frames have no interval; a game frame shown again keeps the one it had.
    if (!(f.interval_ms > 0) || f.interval_ms == last_interval_) return;
    last_interval_ = f.interval_ms;
    work_.push_back(std::max(f.interval_ms, f.gpu_ms));
  }

  // The frames the headset should make. rate_ms: the period SteamVR runs at now; made: what the headset does now, at
  // most what it was asked; third: it can make two out of three. Call several times per second.
  int Update(int64_t now_ms, double rate_ms, int made, bool third) {
    const int64_t span = now_ms - second_ms_;
    if (span < 1000) return want_;
    const bool first = second_ms_ == 0;
    second_ms_ = now_ms;
    std::vector<float> work;
    work.swap(work_);
    if (first || span > 3000) return want_;   // just started, or the PC slept: not a second of the game

    if (made != want_) {
      if (!unanswered_ms_) unanswered_ms_ = now_ms;
      if (now_ms - unanswered_ms_ < kAnswerMs) return want_;
      most_ = made;
      retry_ms_ = now_ms + kRetryMs;
      return Ask(made, now_ms);
    }
    unanswered_ms_ = 0;
    if (now_ms - asked_ms_ < kSettleMs) return want_;
    if (now_ms >= retry_ms_) most_ = 2;
    const int most = std::min(most_, third ? 2 : 1);
    if (made > most) return Ask(most, now_ms);   // another headset app

    if (work.empty()) {
      if (++idle_ < kIdleSeconds) return want_;
      held_.clear();
      up_wait_ = kUpSeconds;
      if (made > 0) {
        Ask(made - 1, now_ms);
        idle_ = kIdleSeconds;   // the next step only waits for this one to settle
      }
      return want_;
    }
    idle_ = 0;

    const double held = double(work.size()) * rate_ms / double(span);
    held_.push_back(held);
    if (held_.size() > kDownSeconds) held_.erase(held_.begin());
    if (made < most && std::count_if(held_.begin(), held_.end(), [](double h) { return h < kHeld; }) >= std::ptrdiff_t(kDownShort)) {
      up_wait_ = up_ms_ && now_ms - up_ms_ < kUndoneMs ? std::min(up_wait_ * 2, kUpSecondsMax) : kUpSeconds;
      return Ask(made + 1, now_ms);
    }

    if (made > 0) {
      std::sort(work.begin(), work.end());
      const bool room = held >= kHeld && work[work.size() * 9 / 10] < kRoom * rate_ms * made / (made + 1);
      room_ = room ? room_ + 1 : std::max(0, room_ - 2);
      if (room_ >= up_wait_) {
        up_ms_ = now_ms;
        return Ask(made - 1, now_ms);
      }
    }
    return want_;
  }

 private:
  int Ask(int made, int64_t now_ms) {
    want_ = made;
    asked_ms_ = now_ms;
    unanswered_ms_ = 0;
    held_.clear();
    room_ = idle_ = 0;
    return want_;
  }

  uint32_t last_index_ = 0;
  float last_interval_ = 0;
  std::vector<float> work_;    // this second's game frames, ms
  std::vector<double> held_;   // the last seconds: frames made / frames asked
  int64_t second_ms_ = 0, asked_ms_ = 0, unanswered_ms_ = 0, retry_ms_ = 0, up_ms_ = 0;
  int want_ = 0, most_ = 2, room_ = 0, idle_ = 0, up_wait_ = kUpSeconds;
};

}  // namespace newlink
