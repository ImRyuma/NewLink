// Encoders share the bitrate over the display's frame rate. A game that makes fewer pictures then leaves part of it unused:
// at 46 pictures per second, 80 Mb/s went out of 150. Each picture is given the share of the missing ones too, up to what
// the headset decodes in time: twice the size once took a PICO 4 from 8 to more than 40 ms a picture.
// Pure logic, checked by tools/frame_budget_test.cpp.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>

namespace newlink {

class FrameBudget {
 public:
  static constexpr float kMost = 3.0f;          // 30 pictures per second at 90 Hz
  static constexpr float kStep = 0.1f;          // tried once per second while the headset decodes in time
  static constexpr float kEasyMs = 10.0f;       // average decode time under which larger pictures are tried
  static constexpr float kLongMs = 13.0f;       // and over which they get smaller; about 8 ms at the plain size
  // shortcut: a PICO 4 Pro often fell far behind over 210 Mb/s for both eyes, whatever the picture size. Larger pictures
  // stay under this per eye; measure other headsets before raising it.
  static constexpr float kMostKbps = 95000.0f;
  static constexpr int64_t kHoldNs = 10'000'000'000;   // after that, before trying again

  // At each picture handed to the encoders (one thread). `fps`: the rate the encoders share the bitrate over.
  void OnPicture(int64_t now_ns, int fps) {
    const int64_t gap = std::clamp<int64_t>(now_ns - last_ns_, 0, kLongestGapNs);
    last_ns_ = now_ns;
    sum_ns_ += gap - gaps_[at_];
    gaps_[at_] = gap;
    at_ = (at_ + 1) % kGaps;
    seen_ = std::min(seen_ + 1, kGaps + 1);   // the first gap is from nowhere
    want_ = seen_ > kGaps ? std::clamp(float(double(sum_ns_) / kGaps * fps / 1e9), 1.0f, kMost) : 1.0f;
  }

  // The headset's decode time over the last second (one thread).
  void OnDecode(float ms, int64_t now_ns) {
    const float most = most_, used = std::min<float>(want_, most);
    if (ms > kLongMs && used > 1.0f) {
      most_ = std::max(1.0f, used * 0.85f);
      hold_until_ns_ = now_ns + kHoldNs;
    } else if (ms > 0 && ms < kEasyMs && want_ > most && now_ns >= hold_until_ns_) {
      most_ = std::min(kMost, most + kStep);
    }
  }

  void Reset() { most_ = 1.0f; hold_until_ns_ = 0; }   // another headset

  // What to multiply the encoders' bitrate (`kbps`, per eye) by, in steps of 5 %: each change reconfigures them.
  float share(int kbps) const {
    const float want = want_, fits = want * kMostKbps / float(std::max(1, kbps));
    return std::max(1.0f, float(int(std::min({want, float(most_), fits}) * 20.0f + 0.01f)) / 20.0f);
  }

 private:
  static constexpr int kGaps = 8;   // pictures averaged: under 0.2 s, so that a game back at full rate is followed at once
  static constexpr int64_t kLongestGapNs = 100'000'000;   // a pause is not a slow game
  int64_t gaps_[kGaps] = {}, sum_ns_ = 0, last_ns_ = 0, hold_until_ns_ = 0;
  int at_ = 0, seen_ = 0;
  std::atomic<float> want_{1.0f}, most_{1.0f};
};

}  // namespace newlink
