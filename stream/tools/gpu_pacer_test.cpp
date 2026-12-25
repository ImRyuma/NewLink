// gpu_pacer_test: runs games of a given CPU and GPU time a frame against the runtime's GPU pacer (runtime/gpu_pacer.h)
// on simulated time: the GPU must stay busy when it is the slow part, a frame must not wait behind others there, and a
// game limited by the headset or its own CPU must not be slowed down.
#include <cmath>
#include <cstdio>
#include <deque>

#include "../runtime/gpu_pacer.h"

using newlink_openxr::GpuPacer;

static int failures = 0;

struct Result { double period, latency; };   // ms: between frames, from a frame's start to the GPU finishing it

// main: CPU time on the thread that calls xrWaitFrame. render: then on a render thread, which draws a frame while the main
// thread prepares the next one (0: a single thread does both). gpu(frame): GPU time, all of it after xrEndFrame.
template <typename Gpu>
static Result Run(double main_ms, double render_ms, double display_ms, Gpu gpu, int frames = 400) {
  const auto ns = [](double ms) { return int64_t(ms * 1e6); };
  GpuPacer pacer;
  std::deque<int64_t> finishes, submits;   // still to come
  int64_t now = 0, gpu_free = 0, last_submit = 0, first = 0, start = 0;
  uint64_t submitted = 0;
  double latency = 0;
  const int skip = frames / 2;
  // Everything that happens up to t, in order.
  const auto advance = [&](int64_t t) {
    while (true) {
      const int64_t s = submits.empty() ? INT64_MAX : submits.front(), f = finishes.empty() ? INT64_MAX : finishes.front();
      if (std::min(s, f) > t) break;
      if (s <= f) { pacer.Submitted(++submitted, s); submits.pop_front(); }
      else { pacer.Finished(f); finishes.pop_front(); }
    }
    now = std::max(now, t);
  };
  for (int k = 1; k <= frames; k++) {
    // xrWaitFrame: the GPU, then the headset's next frame.
    int64_t next;
    while ((next = pacer.NextStart(!submits.empty())) > now) {
      for (const auto* events : {&submits, &finishes})   // each one may change the answer
        if (!events->empty()) next = std::min(next, events->front());
      advance(next);
    }
    if (display_ms > 0) advance((now / ns(display_ms) + 1) * ns(display_ms));
    start = now;
    if (k == skip) first = start;
    pacer.Started(k, start);
    const int64_t submit = std::max(start + ns(main_ms), last_submit) + ns(render_ms);
    last_submit = submit;
    submits.push_back(submit);
    gpu_free = std::max(gpu_free, submit) + ns(gpu(k));
    finishes.push_back(gpu_free);
    if (k >= skip) latency += (gpu_free - start) / 1e6;
    advance(render_ms > 0 ? start + ns(main_ms) : submit);   // where the main thread calls xrWaitFrame again
  }
  return {(start - first) / 1e6 / (frames - skip), latency / (frames - skip + 1)};
}

static void Check(const char* what, Result r, double period, double max_latency) {
  const bool ok = std::fabs(r.period - period) < 0.2 && r.latency <= max_latency;
  std::printf("%s  %-58s every %5.2f ms (%5.2f expected), %5.2f ms old (at most %5.2f)\n", ok ? "ok  " : "FAIL", what, r.period,
              period, r.latency, max_latency);
  if (!ok) failures++;
}

int main() {
  const auto fixed = [](double ms) { return [ms](int) { return ms; }; };
  // The GPU is the slow part: its own rate, and a frame waits there for the margin (1 ms) only.
  Check("single thread, GPU 15 ms, CPU 5 ms", Run(5, 0, 0, fixed(15)), 15, 21.2);
  Check("single thread, GPU 12 ms, CPU 1 ms", Run(1, 0, 0, fixed(12)), 12, 14.2);
  Check("render thread, GPU 15 ms, CPU 4 + 5 ms", Run(4, 5, 0, fixed(15)), 15, 25.2);
  Check("GPU 40 ms, CPU 5 ms", Run(5, 0, 0, fixed(40)), 40, 46.2);
  Check("GPU 13 to 17 ms, CPU 5 ms", Run(5, 0, 0, [](int k) { return 15 + 2 * std::sin(k * 0.7); }), 15, 26);
  // It gets faster: found again within the first half, not measured.
  Check("GPU 20 ms, then 9 ms", Run(3, 0, 0, [](int k) { return k < 100 ? 20.0 : 9.0; }), 9, 13.2);
  // It gets slower: the frames queued before the durations are known go away.
  Check("headset 11.1 ms, GPU 6 ms, then 30 ms", Run(3, 0, 11.1, [](int k) { return k < 100 ? 6.0 : 30.0; }), 33.3, 33.2);
  Check("GPU 6 ms, then 30 ms", Run(3, 0, 0, [](int k) { return k < 100 ? 6.0 : 30.0; }), 30, 34.2);
  // Something else is the slow part: left alone.
  Check("headset 11.1 ms, GPU 7 ms, CPU 2 ms", Run(2, 0, 11.1, fixed(7)), 11.1, 9.1);
  Check("headset 11.1 ms, GPU 10.5 ms, CPU 4 ms", Run(4, 0, 11.1, fixed(10.5)), 11.1, 14.6);
  Check("CPU 20 ms, GPU 8 ms", Run(20, 0, 0, fixed(8)), 20, 28.1);
  Check("render thread, headset 11.1 ms, CPU 5 + 8 ms, GPU 9 ms", Run(5, 8, 11.1, fixed(9)), 11.1, 22.1);
  Check("render thread, headset 11.1 ms, CPU 8 + 10 ms, GPU 10 ms", Run(8, 10, 11.1, fixed(10)), 11.1, 28.1);
  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
