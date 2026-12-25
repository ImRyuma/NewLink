// Shared memory between NewLink's OpenXR runtime (newlink-openxr.dll, loaded by the game) and the NewLink server
// process that talks to the headset (for now newlink_desktop.exe --runtime). Shared by both sides.
//
// Server -> runtime: the headset's description (HeadsetInfo, the GPU to render on, the render size) and its latest
// tracking sample (poses and controller inputs), plus a named event set at every sample (the runtime paces
// xrWaitFrame on it), plus the hand joints and eye gaze while the runtime asks for them (wanted_tracking).
// Runtime -> server: eye pictures (with a named event set at every one) and haptics.
//
// Eye pictures: kSlots slots of two D3D11 textures (one per eye) created by the runtime with
// D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, opened by the server with their (process-independent) shared handle. They are
// what the video encoder takes, NV12 at the encoded size (BT.709, limited range), edge compression included: the
// runtime draws the game's layers straight into them, so that a frame costs one GPU pass, in the game's own process,
// and the server none. The keyed mutex says who may touch a slot: key kKeyFree, the runtime may write it; key
// kKeyReady, it holds a picture the server has not taken yet. The runtime overwrites a ready slot the server did not
// take (the server only wants the latest picture), so it never waits on the server. Slot fields are written and read
// only while holding both of its textures' mutexes. A picture is announced (`latest`, then the event) once the GPU has
// finished it: the server never waits for the game's rendering. See PickSlot and nl_runtime_test.cpp.
#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "nl_protocol.h"

namespace nlr {

#ifndef NLR_NAME   // a test build gives its own, to run next to NewLink's server
#define NLR_NAME L"Local\\NewLinkRuntime"
#endif
constexpr wchar_t kShmName[] = NLR_NAME;
constexpr wchar_t kTrackingEvent[] = NLR_NAME L"Tracking";
constexpr wchar_t kFrameEvent[] = NLR_NAME L"Frame";
constexpr uint32_t kMagic = 0x52584C4E;  // "NLXR"
constexpr uint32_t kVersion = 4;
constexpr int kSlots = 3;
constexpr UINT64 kKeyFree = 0, kKeyReady = 1;
// The server counts as gone when its heartbeat is older than this (it beats at least every 100 ms).
constexpr uint64_t kServerTimeoutMs = 2000;

// One writer, any number of readers that copy the value and retry when the writer was in the middle of it.
template <typename T>
struct Seq {
  std::atomic<uint32_t> seq{0};
  T value{};
  void Write(const T& v) {
    const uint32_t s = seq.load(std::memory_order_relaxed);
    seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(&value, &v, sizeof v);
    seq.store(s + 2, std::memory_order_release);
  }
  // false: no value written yet, or the writer kept changing it.
  bool Read(T* out) const {
    for (int i = 0; i < 1000; i++) {
      const uint32_t s = seq.load(std::memory_order_acquire);
      if (s == 0) return false;
      if (s & 1) { YieldProcessor(); continue; }
      std::memcpy(out, &value, sizeof *out);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (seq.load(std::memory_order_relaxed) == s) return true;
    }
    return false;
  }
};

struct Headset {
  nlp::HeadsetInfo info;      // as the headset sent it (FOV angles, eye offsets, refresh rate, name)
  LUID adapter;               // the server's GPU: the game must render on it
  uint32_t width, height;     // per eye, the render size the server asks for
  uint32_t encode_size;       // per eye, the size of the (square) pictures it encodes
  float warp_center, warp_edge;  // their edge compression (nlp::EdgeWarp::Make, StreamConfig's values), 0: none
};

struct Slot {
  uint64_t frame;             // runtime frame counter, 0: never written
  float pose[7];              // head pose the pictures were rendered for (nl_protocol.h layout, headset stage space)
  int64_t pose_time;          // Tracking::time of that pose
  float fov[2][4];            // per eye: tangents left right up down (StreamConfig.fov layout, left and down < 0)
  uint32_t size;              // both textures, width and height
  uint32_t reserved;
  uint64_t texture[2];        // shared handles (IDXGIResource::GetSharedHandle) of the left and right eye textures
};

struct Shared {
  uint32_t magic, version;
  // Server side.
  std::atomic<uint32_t> server_pid;
  std::atomic<uint64_t> server_alive;   // GetTickCount64() of the server's last heartbeat, 0: the server left
  std::atomic<uint32_t> connected;      // 1 while the headset is connected and Headset is valid
  Seq<Headset> headset;
  Seq<nlp::Tracking> tracking;
  // Runtime side.
  std::atomic<uint32_t> client_pid;     // 0: no game
  std::atomic<uint64_t> latest;         // (frame << 8) | slot of the last picture finished, 0: none
  Slot slots[kSlots];
  Seq<nlp::Haptics> haptics[2];         // latest request per hand, amplitude 0 stops
  std::atomic<uint32_t> wanted_tracking;  // nlp::TrackingFlags the game needs (kTrackHands, kTrackGaze)
  // Server side, while asked.
  Seq<nlp::Hands> hands;
  Seq<nlp::Gaze> gaze;
  // Touch Pro's and Touch Plus's own sensors (server side) and Touch Pro's own motors (runtime side: [hand][motor]).
  Seq<nlp::ExtraInputs> extra;
  Seq<nlp::LocalHaptics> local_haptics[2][nlp::kMotorCount];
};

inline uint64_t PackLatest(uint64_t frame, int slot) { return (frame << 8) | uint64_t(slot); }
inline uint64_t LatestFrame(uint64_t v) { return v >> 8; }
inline int LatestSlot(uint64_t v) { return int(v & 0xFF); }

// The slot the runtime writes next: the slots after the last one written, in turn, skipping the one the server holds
// (try_acquire returns false for it). Returns -1 when none could be taken.
template <typename TryAcquire>
int PickSlot(int last, TryAcquire try_acquire) {
  for (int i = 1; i <= kSlots; i++) {
    const int s = (last + i) % kSlots;
    if (try_acquire(s)) return s;
  }
  return -1;
}

inline bool ServerAlive(const Shared* sh) {
  const uint64_t t = sh->server_alive.load(std::memory_order_acquire);
  return sh->magic == kMagic && sh->version == kVersion && t && GetTickCount64() - t < kServerTimeoutMs;
}

}  // namespace nlr
