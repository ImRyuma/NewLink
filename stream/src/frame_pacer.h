// Frame pacing for the NewLink headset app: locks the PC's frame clock (SteamVR vsync) to the headset's own frames,
// so that each streamed picture reaches the headset a little before the headset frame that shows it.
//
// - Phase: the headset sends one Tracking message per frame. Network delay only ever adds to their arrival time, so
//   the earliest arrival phase over the last second is the best estimate of the headset's frame phase.
// - Offset: how long after that phase the PC starts its frame. The headset reports its slack (time between a
//   picture being ready and the frame that shows it); the offset moves until the 5th percentile of the slack is
//   about TargetSlackMs. Too much slack is wasted latency, none means pictures get replaced before being shown.
//   The minimum is not used: one late frame per second (Wi-Fi, a slow game frame) would keep pulling the phase.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace newlink {

class FramePacer {
 public:
  // Half a frame, 6 ms at most: an early or late picture then stays on the right side of its frame. 2 ms was less than
  // the network's own variation, so pictures kept missing their frame.
  static double TargetSlackMs(int64_t period_ns) { return std::min(6.0, double(period_ns) / 2e6); }
  static constexpr double kDeadBandMs = 0.75;

  static int64_t Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  void OnHeadsetFrame() {
    std::lock_guard<std::mutex> l(mu_);
    arrivals_[count_++ % kN] = Now();
  }

  // Once per headset statistics message (once per second). `buffer`: pictures the headset may keep waiting. The first one
  // was always counted as slack; the whole frames the others wait are wanted, and taking them back would empty the buffer.
  void OnStats(double slack_p05_ms, uint32_t shown, int64_t period_ns, uint32_t buffer = 1) {
    if (!shown || period_ns <= 0 || !following_) return;
    const double period_ms = double(period_ns) / 1e6;
    if (buffer > 1) slack_p05_ms -= std::clamp(std::floor(slack_p05_ms / period_ms), 0.0, double(buffer - 1)) * period_ms;
    double err = slack_p05_ms - TargetSlackMs(period_ns);
    if (std::abs(err) < kDeadBandMs) return;
    std::lock_guard<std::mutex> l(mu_);
    double adj_ms = std::clamp(err * 0.3, -1.0, 1.0);
    offset_ns_ = Wrap(offset_ns_ + int64_t(adj_ms * 1e6), period_ns);
  }

  // Time of the next PC frame after the one at prev_ns: one period later, nudged towards the headset's phase.
  int64_t Next(int64_t prev_ns, int64_t period_ns) {
    int64_t next = prev_ns + period_ns;
    int64_t phase;
    if (!Phase(period_ns, &phase)) {
      locked_ = false;
      return next;
    }
    int64_t target = Wrap(phase + offset_ns(), period_ns);
    int64_t err = Wrap(target - Wrap(next, period_ns) + period_ns / 2, period_ns) - period_ns / 2;  // [-P/2, P/2)
    // Fast until first locked, then gentle (SteamVR's own timing dislikes sudden vsync jumps).
    int64_t step = !ever_locked_ && std::abs(err) > period_ns / 8 ? 1000000 : 150000;
    locked_ = std::abs(err) < 500000;
    if (locked_) ever_locked_ = true;
    return next + std::clamp(err / 4, -step, step);
  }

  // Sleeps until a FramePacer::Now() time with sub-millisecond precision. Plain sleeps follow the Windows timer
  // resolution (up to 15.6 ms), which sends frames in bursts; a high-resolution waitable timer does not.
  static void SleepUntil(int64_t t_ns) {
#ifdef _WIN32
    thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    int64_t wait = t_ns - Now();
    if (wait > 300000 && timer) {
      LARGE_INTEGER due;
      due.QuadPart = -(wait - 200000) / 100;  // relative, 100 ns units; wake 0.2 ms early
      if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 1000);
    } else if (!timer) {
      // Windows before 10 1803 has no high-resolution timer: plain 1 ms sleeps until 2 ms before, so the loop below
      // never spins a whole frame (at the vsync thread's priority that would take a CPU core).
      while (t_ns - Now() > 2000000) Sleep(1);
    }
    while (Now() < t_ns) std::this_thread::yield();  // last fraction of a millisecond
#else
    std::this_thread::sleep_until(std::chrono::steady_clock::time_point(std::chrono::nanoseconds(t_ns)));
#endif
  }

  // Whether the game keeps up with the headset: SteamVR presented at least 95 % of the vsyncs over the last second
  // (back to no under 85 %). The headset's phase is only worth following then. A game far below the refresh rate (a
  // heavy VRChat world) misses its vsync anyway, and following the headset while it did made it slower still (19
  // pictures per second instead of 26 on an RTX 4070 Laptop) and jerky; a steady clock does not.
  bool GameKeepsUp(uint64_t presents, int64_t now_ns, int64_t period_ns) {
    if (!window_ns_) { window_ns_ = now_ns; window_presents_ = presents; return keeps_up_; }
    const int64_t span = now_ns - window_ns_;
    if (span < 1000000000) return keeps_up_;
    const double ratio = double(presents - window_presents_) * double(period_ns) / double(span);
    if (ratio < 0.85) keeps_up_ = false;
    else if (ratio >= 0.95) keeps_up_ = true;
    window_ns_ = now_ns;
    window_presents_ = presents;
    return keeps_up_;
  }

  int64_t offset_ns() const {
    std::lock_guard<std::mutex> l(mu_);
    return offset_ns_;
  }
  bool locked() const { return locked_; }
  // Whether the PC's frames follow Next. On a steady clock the slack drifts by itself: the offset must not chase it.
  void SetFollowing(bool on) { following_ = on; }

 private:
  static constexpr size_t kN = 128;
  static int64_t Wrap(int64_t v, int64_t p) { return ((v % p) + p) % p; }

  bool Phase(int64_t period_ns, int64_t* phase) {
    std::lock_guard<std::mutex> l(mu_);
    size_t n = std::min<size_t>(count_, kN);
    if (n < 30) return false;
    int64_t now = Now(), newest = arrivals_[(count_ - 1) % kN];
    if (now - newest > 100000000) return false;  // no headset frames lately
    int64_t ref = Wrap(newest, period_ns), best = INT64_MAX;
    for (size_t i = 0; i < n; i++) {
      int64_t a = arrivals_[(count_ - 1 - i) % kN];
      if (now - a > 1000000000) break;
      int64_t d = Wrap(Wrap(a, period_ns) - ref + period_ns / 2, period_ns) - period_ns / 2;
      best = std::min(best, d);
    }
    *phase = Wrap(ref + best, period_ns);
    return true;
  }

  mutable std::mutex mu_;
  int64_t arrivals_[kN] = {};
  size_t count_ = 0;
  int64_t offset_ns_ = 0;
  std::atomic<bool> locked_{false}, following_{true};
  bool ever_locked_ = false;
  // GameKeepsUp (vsync thread only).
  int64_t window_ns_ = 0;
  uint64_t window_presents_ = 0;
  bool keeps_up_ = true;
};

}  // namespace newlink
