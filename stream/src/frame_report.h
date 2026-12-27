// What the driver tells SteamVR about each frame (IVRDriverDirectModeComponent::GetFrameTiming), and which of SteamVR's
// Presents bring a new picture of the game. Pure logic, checked by tools/pacer_test.cpp.
#pragma once
#include <cstdint>
#include <cstring>

namespace newlink {

// SteamVR's VRCompositor_ReprojectionReason_* (openvr_driver.h).
constexpr uint32_t kReasonCpu = 0x01, kReasonGpu = 0x02;

// With its menu open, SteamVR presents at the refresh rate by itself and gives the same game picture again: the pose it
// was rendered with is then the same to the bit. A headset lying still gives equal poses to new pictures too: only then
// does the texture decide (a game goes round its three).
class GamePictures {
 public:
  // At each Present: the scene's render pose and texture, and the headset's pose now (x y z w, x y z).
  // Whether the game's picture is a new one.
  bool IsNew(const float (&pose)[7], const void* texture, const float (&head)[7]) {
    const bool same_pose = any_ && !std::memcmp(pose, pose_, sizeof pose_);
    const bool still = any_ && !std::memcmp(head, head_, sizeof head_);
    if (same_pose && !(still && texture != texture_)) return false;
    std::memcpy(pose_, pose, sizeof pose_);
    std::memcpy(head_, head, sizeof head_);
    texture_ = texture;
    any_ = true;
    return true;
  }

 private:
  bool any_ = false;
  float pose_[7] = {}, head_[7] = {};   // of the last new picture
  const void* texture_ = nullptr;
};

// Why the game missed a frame, from SteamVR's own times of it, 0 when they do not show it: its GPU work was longer than
// a frame, or else its cycle was (m_flClientFrameIntervalMs, which leaves out the wait for SteamVR's poses: about 5 ms in
// a game at 90 fps with time to spare).
inline uint32_t LateReason(double cycle_ms, double gpu_ms, double period_ms) {
  if (gpu_ms > period_ms) return kReasonGpu;
  return cycle_ms > period_ms ? kReasonCpu : 0;
}

// What became of the last Present. kHeld: NewLink itself kept SteamVR for long in it.
enum class Presented { kNoHeadset, kShown, kHeld, kLost };

struct FrameReport {
  uint32_t dropped;   // additional times the previous picture was shown
  uint32_t reasons;   // kReason*, not 0: the headset reprojected the last picture meanwhile
};

// `dropped` as SteamVR counted it. The display frames a slow game missed are reprojected: the headset turns its last
// picture to the head. Those NewLink may have caused, or that nothing explains, stay dropped.
inline FrameReport ReportFrame(uint32_t dropped, Presented last, bool new_picture, uint32_t reasons) {
  if (last == Presented::kLost) return {dropped + 1, 0};
  if (last != Presented::kShown || !reasons || (!dropped && new_picture)) return {dropped, 0};
  return {0, reasons};
}

}  // namespace newlink
