// Checks the VIVE Ultimate Trackers message (nl_protocol.h) between apps of different ages.
// Build: stream/build.ps1 -Targets vive_tracker_test.
#include <cstdio>
#include <vector>

#include "../src/nl_protocol.h"

static int failures = 0;
static void Check(bool ok, const char* what) {
  if (!ok) failures++;
  std::printf("%s %s\n", ok ? "ok    " : "FAILED", what);
}

// A message as a headset app with `slots` slots sends it, each tracked at x = slot + 1.
static std::vector<uint8_t> Message(uint32_t slots) {
  const int64_t time = 42;
  std::vector<uint8_t> m(12 + slots * sizeof(nlp::ViveTracker));
  std::memcpy(m.data(), &time, 8);
  std::memcpy(m.data() + 8, &slots, 4);
  for (uint32_t i = 0; i < slots; i++) {
    const nlp::ViveTracker t{0xF, {0, 0, 0, 1, float(i + 1), 0, 0}};
    std::memcpy(m.data() + 12 + i * sizeof t, &t, sizeof t);
  }
  return m;
}

int main() {
  nlp::ViveTrackers v;
  auto m = Message(nlp::kViveTrackerSlots);
  Check(m.size() == sizeof v && sizeof v == 172, "layout: 12 bytes, then 32 per slot");
  Check(nlp::ReadViveTrackers(m.data(), m.size(), &v) && v.time == 42 && v.trackers[4].tracked() && v.trackers[4].pose[4] == 5,
        "same slots on both sides");
  Check(!nlp::ReadViveTrackers(m.data(), m.size() - 1, &v) && !nlp::ReadViveTrackers(m.data(), 11, &v), "cut short: refused");
  m = Message(2);
  Check(nlp::ReadViveTrackers(m.data(), m.size(), &v) && v.trackers[1].tracked() && !v.trackers[2].tracked(),
        "fewer slots: the others are not tracked");
  m = Message(20);
  Check(nlp::ReadViveTrackers(m.data(), m.size(), &v) && v.count == nlp::kViveTrackerSlots && v.trackers[4].pose[4] == 5,
        "more slots: the extra ones are skipped");
  Check(!nlp::ViveTracker{0x3, {}}.tracked() && !nlp::ViveTracker{0x7, {}}.tracked() && !nlp::ViveTracker{0, {}}.tracked(),
        "a pose only remembered or estimated is not tracked");
  Check(!nlp::ViveTracker{nlp::kViveTrackerActive | 0x3, {}}.tracked() && nlp::ViveTracker{nlp::kViveTrackerActive | 0xF, {}}.tracked(),
        "active is not tracked");
  m = Message(0);
  Check(nlp::ReadViveTrackers(m.data(), m.size(), &v) && v.count == 0 && !v.trackers[0].tracked(), "refused: no slot");
  Check(nlp::ViveTrackerSlot("/user/xr_tracker_htc/vive_ultimate_tracker_3/input/entity_htc/pose", 0) == 3 &&
            nlp::ViveTrackerSlot("/user/xr_tracker_htc/vive_self_tracker_4/input/entity_htc/pose", 9) == 4 &&
            nlp::ViveTrackerSlot("/user/xr_tracker_htc/tracker_12", 0) == 2 &&
            nlp::ViveTrackerSlot("/user/xr_tracker_htc/waist/input/entity_htc/pose", 1) == 1,
        "slot: the number of the name, else its place");
  std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
