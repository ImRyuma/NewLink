// NewLink OpenXR runtime: when the application may start its next frame, so that it does not run ahead of the GPU.
// Nothing else holds it back (it does not present): a game the GPU cannot keep up with would queue frame after frame,
// and its pictures reach the headset seconds late. A frame starts just early enough to follow the earlier ones on the
// GPU without a gap: any sooner, it would only wait in the queue while its head pose ages.
// Times in ns, from any steady clock. Not thread-safe. Checked by tools/gpu_pacer_test.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>

namespace newlink_openxr {

    class GpuPacer {
      public:
        static constexpr int64_t kWait = INT64_MAX;

        // xrWaitFrame() returns for this frame (numbered from 1).
        void Started(uint64_t frame, int64_t now) {
            m_startedAt[frame % kHistory] = now;
        }
        // xrEndFrame(): the GPU has all of this frame's work.
        void Submitted(uint64_t frame, int64_t now) {
            m_cpu[m_submitted % kHistory] = now - m_startedAt[frame % kHistory];
            m_submittedAt[m_submitted % kHistory] = now;
            m_submitted++;
        }
        // The GPU has finished the oldest frame it had.
        void Finished(int64_t now) {
            const uint64_t i = m_finished % kHistory;
            m_gpu[i] = now - std::max(m_finishedAt, m_submittedAt[i]);
            m_finishedAt = now;
            m_finished++;
        }

        // When the next frame may start: a time (in the past: at once), or kWait: not before Finished() is called again.
        // It changes with every call above. onCpu: a frame is started but not submitted (a game with a render thread
        // starts one while it draws the last one).
        int64_t NextStart(bool onCpu) const {
            const int64_t ahead = int64_t(m_submitted - m_finished) + onCpu;
            if (ahead > 2) {
                return kWait;   // whatever the durations below say: they follow a sudden change a few frames late
            }
            if (ahead == 0 || m_finished < kHistory) {
                return 0;
            }
            // The frames ahead leave the GPU one GPU frame after the other. Cautious on both durations (the shortest GPU
            // frame, the longest CPU one of the last few): a gap on the GPU costs frame rate.
            return m_finishedAt + ahead * *std::min_element(std::begin(m_gpu), std::end(m_gpu)) -
                   *std::max_element(std::begin(m_cpu), std::end(m_cpu)) - kMargin;
        }

      private:
        static constexpr uint64_t kHistory = 8;
        static constexpr int64_t kMargin = 1'000'000;

        int64_t m_startedAt[kHistory]{}, m_submittedAt[kHistory]{};
        int64_t m_cpu[kHistory]{}, m_gpu[kHistory]{};
        int64_t m_finishedAt{0};
        uint64_t m_submitted{0}, m_finished{0};
    };

} // namespace newlink_openxr
