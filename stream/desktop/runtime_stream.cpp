// newlink_desktop --runtime: the server side of NewLink's own OpenXR runtime (stream/runtime, newlink-openxr.dll).
// Instead of the PC screen, it streams the eye pictures an OpenXR game submits through that runtime, and hands the
// headset's tracking (poses, controller inputs) to the runtime. The game and this process share nl_runtime.h's shared
// memory and D3D11 textures with keyed mutexes. Proof of concept: later, one NewLink server process serves the
// SteamVR driver, this runtime and desktop mode.
//
// Threads: the frame thread waits for the game's pictures, encodes the left eye and sends it, while a second one does
// the same for the right eye; the main thread does all the rest, which must neither delay a picture nor wait for one.
//
//   newlink_desktop.exe --runtime 1 --host <headset IP> [--eye-size N] [--encode-size N] [--warp-edge percent]
//                       [--bitrate kbps] [--audio "" | off | <device>] [--mic "" | off | <device>] [--fps N]
//                       [--parent <pid>]
// It runs until the parent process ends (or Ctrl+C); games come and go meanwhile.
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "runtime_stream.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <timeapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../driver/rate_control.h"
#include "../src/audio.h"
#include "../src/encoder_mf.h"
#include "../src/encoder_nvenc.h"
#include "../src/newlink_link.h"
#include "../src/nl_protocol.h"
#include "../src/nl_runtime.h"
#include "../src/thread_qos.h"
#include "headset_feedback.h"

using Microsoft::WRL::ComPtr;

namespace {

void Log(const std::string& s) {
  std::printf("%s\n", s.c_str());
  std::fflush(stdout);
}

int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

class RuntimeStream {
 public:
  explicit RuntimeStream(RuntimeStreamOptions o);
  ~RuntimeStream();
  int Run();

 private:
  bool CreateShared();
  bool CreateDevice();
  void OnMessage(uint8_t type, const uint8_t* data, size_t size);
  void OnStats(const nlp::Stats& s);
  void SendConfig();
  void FrameLoop();
  bool TakeFrame(nlr::Slot* meta);   // the latest picture pair, held until ReleaseFrame(); false: none new
  void ReleaseFrame(UINT64 key);
  void DropTextures();
  bool EnsureEncoders(const nlr::Slot& meta);
  bool AdaptBitrate();       // to what the network carries; false: far behind, a picture would only wait there
  void EncodeFrame(const nlr::Slot& meta);
  std::unique_ptr<newlink::VideoEncoder> CreateEncoder(const newlink::EncoderConfig& ec, std::string* err);
  void EncodeEye(int e);     // encodes and sends nv12_[e] as header_[e] says
  void RightEyeLoop();
  void ForwardHaptics();
  void WriteLive();

  RuntimeStreamOptions o_;
  nlp::EdgeWarp warp_;
  newlink::NewLinkLink link_;
  newlink::AudioCapture audio_;
  newlink::AudioPlayback mic_;
  std::string mic_name_;   // the virtual audio cable the headset microphone plays into; "" none
  HANDLE mapping_ = nullptr, tracking_event_ = nullptr, frame_event_ = nullptr;
  nlr::Shared* sh_ = nullptr;
  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext> ctx_;
  LUID luid_{};
  // The frame thread's.
  struct Picture {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIKeyedMutex> mutex;
  };
  std::map<uint64_t, Picture> opened_;   // the runtime's shared textures, by handle
  Picture* taken_[2] = {};
  std::unique_ptr<newlink::VideoEncoder> enc_[2];
  uint32_t enc_size_ = 0;
  int enc_fps_ = 0, enc_kbps_ = 0;
  newlink::RateController rate_;
  uint64_t rate_written_ = 0;   // on the current connection
  // NVENC reads the runtime's textures themselves. Other encoders, which may keep theirs a while, get a copy.
  bool direct_ = true;
  ComPtr<ID3D11Texture2D> copy_[2];
  uint64_t last_frame_ = 0;
  uint32_t frame_ = 0;
  // The right eye's thread works between right_go_ and right_done_ only.
  std::thread frames_, right_;
  HANDLE right_go_ = nullptr, right_done_ = nullptr;
  std::atomic<bool> stop_{false};
  ID3D11Texture2D* nv12_[2] = {};
  nlp::VideoHeader header_[2] = {};
  std::vector<uint8_t> out_[2];   // the coded picture; empty: the encoder failed
  std::mutex info_mu_;
  nlp::HeadsetInfo info_{};
  bool have_info_ = false;
  std::atomic<bool> connected_{false}, key_{true}, resend_{false}, pico_{false};
  uint32_t tracking_ = 0;   // TrackingFlags asked from the headset (what the game wants)
  uint32_t audio_seq_ = 0, haptic_seq_[2] = {};
  std::atomic<int> fps_{90};
  // From the headset's statistics (OnStats).
  newlink::QueueDrain drain_;
  std::atomic<bool> leave_out_{false};    // the next picture
  std::atomic<float> latency_ms_{0};      // from a tracking sample to the display of the picture made with it
  std::atomic<int> controller_prediction_ms_{0};   // the user's setting, added to it for the controllers
  ULONGLONG stats_logged_ = 0;
  // Counted for runtime-live.json (WriteLive), once a second.
  std::string gpu_name_;
  struct Live {
    int taken = 0, encoded = 0;
    int skipped_network = 0;   // left out by AdaptBitrate
    uint64_t skipped = 0;   // game pictures replaced by a newer one before this server took them
    double enc_ms_sum = 0, enc_ms_max = 0;
    uint64_t bytes = 0;
  } live_;
  std::string encoder_name_;
  float queue_ms_ = 0, rtt_ms_ = 0;
  int rate_kbps_ = 0;   // per eye, as adapted
  // From a tracking sample's arrival to the left eye's picture being sent, since the last statistics.
  struct Arrival {
    int64_t pose_time;
    std::chrono::steady_clock::time_point at;
  };
  std::array<Arrival, 64> arrivals_{};
  size_t arrival_ = 0;
  double on_pc_ms_ = 0;
  int on_pc_n_ = 0;
  std::mutex live_mu_;   // everything from live_ on
  ULONGLONG live_at_ = 0;
};

RuntimeStream::RuntimeStream(RuntimeStreamOptions o) : o_(std::move(o)), link_(o_.host, 0) {
  if (o_.encode_size <= 0 || o_.encode_size >= o_.eye_size) {
    o_.encode_size = o_.eye_size;
  } else if (o_.warp_edge_pct > 0) {   // as the SteamVR driver (server.h, ServerSettings::Warp)
    const float r = float(o_.encode_size) / float(o_.eye_size), edge = o_.warp_edge_pct / 100.0f;
    warp_ = nlp::EdgeWarp::Make(std::max(0.1f, nlp::EdgeWarp::CenterForOneToOne(edge, r)), edge, r);
  }
}

RuntimeStream::~RuntimeStream() {
  stop_ = true;
  if (frames_.joinable()) {
    SetEvent(frame_event_);
    frames_.join();
  }
  if (right_.joinable()) {
    SetEvent(right_go_);
    right_.join();
  }
  if (right_go_) CloseHandle(right_go_);
  if (right_done_) CloseHandle(right_done_);
  if (sh_) {
    sh_->connected.store(0);
    sh_->server_alive.store(0);
    UnmapViewOfFile(sh_);
  }
  if (mapping_) CloseHandle(mapping_);
  if (tracking_event_) CloseHandle(tracking_event_);
  if (frame_event_) CloseHandle(frame_event_);
}

bool RuntimeStream::CreateShared() {
  mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(nlr::Shared), nlr::kShmName);
  if (!mapping_) return false;
  const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;   // a game still holds it from an earlier server
  sh_ = static_cast<nlr::Shared*>(MapViewOfFile(mapping_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(nlr::Shared)));
  tracking_event_ = CreateEventW(nullptr, FALSE, FALSE, nlr::kTrackingEvent);
  frame_event_ = CreateEventW(nullptr, FALSE, FALSE, nlr::kFrameEvent);
  if (!sh_ || !tracking_event_ || !frame_event_) return false;
  if (existed && (sh_->magic != nlr::kMagic || sh_->version != nlr::kVersion)) {
    Log("runtime: the shared memory belongs to another NewLink version");
    return false;
  }
  sh_->magic = nlr::kMagic;
  sh_->version = nlr::kVersion;
  sh_->server_pid.store(GetCurrentProcessId());
  sh_->connected.store(0);
  sh_->server_alive.store(GetTickCount64());
  for (int i = 0; i < 2; i++) haptic_seq_[i] = sh_->haptics[i].seq.load();
  last_frame_ = nlr::LatestFrame(sh_->latest.load());
  return true;
}

bool RuntimeStream::CreateDevice() {
  // The default adapter: games render on it (the runtime announces its LUID), the shared textures live on it.
  D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                               D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, &fl, 1,
                               D3D11_SDK_VERSION, &device_, nullptr, &ctx_))) {
    Log("runtime: D3D11CreateDevice failed");
    return false;
  }
  ComPtr<ID3D10Multithread> mt;
  if (SUCCEEDED(ctx_.As(&mt))) mt->SetMultithreadProtected(TRUE);
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC desc{};
  if (FAILED(device_.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc))) return false;
  luid_ = desc.AdapterLuid;
  char name[128];
  std::snprintf(name, sizeof name, "runtime: GPU %ls", desc.Description);
  gpu_name_ = name + std::strlen("runtime: GPU ");
  Log(name);
  return true;
}

void RuntimeStream::SendConfig() {
  nlp::HeadsetInfo i;
  {
    std::lock_guard<std::mutex> l(info_mu_);
    if (!have_info_) return;
    i = info_;
  }
  nlp::StreamConfig c{};
  c.codec = nlp::kHevc;
  // No game: a picture size of 0, on which the headset stops its decoders and drops the last picture (no frozen game
  // picture). A game that comes gets the real size, which restarts them.
  if (sh_->client_pid.load()) {
    c.width = c.height = uint32_t(o_.encode_size);
    c.output_size = uint32_t(o_.eye_size);
  }
  if (warp_.on) {
    c.warp_center = warp_.center;
    c.warp_edge = warp_.edge;
  }
  c.fps = float(fps_);
  c.bitrate_kbps = uint32_t(o_.bitrate_kbps);
  c.audio = o_.audio == "off" ? 0 : nlp::kAudioToHeadset;
  // The game renders with the headset's own FOV (the runtime does not let it change).
  for (int e = 0; e < 2; e++)
    for (int k = 0; k < 4; k++) c.fov[e][k] = std::tan(i.fov[e][k]);
  c.color_mode = nlp::kColorNatural;
  c.mode = nlp::kModeVr;
  c.tracking = tracking_;
  if (!mic_name_.empty()) c.audio |= nlp::kMicToPc;
  link_.Send(nlp::kStreamConfig, &c, sizeof c);
  key_ = true;
}

void RuntimeStream::OnMessage(uint8_t type, const uint8_t* data, size_t size) {
  switch (type) {
    case nlp::kHeadsetInfo: {
      if (size < sizeof(nlp::HeadsetInfo)) return;
      nlr::Headset h{};
      std::memcpy(&h.info, data, sizeof h.info);
      h.adapter = luid_;
      h.width = h.height = uint32_t(o_.eye_size);
      h.encode_size = uint32_t(o_.encode_size);
      h.warp_center = warp_.center;
      h.warp_edge = warp_.edge;
      // The rate asked for (SendConfig: the headset switches to it) is the one games pace themselves on.
      if (o_.fps > 0) h.info.refresh_hz = float(o_.fps);
      {
        std::lock_guard<std::mutex> l(info_mu_);
        info_ = h.info;
        have_info_ = true;
        if (h.info.refresh_hz > 20 && h.info.refresh_hz < 1000) fps_ = int(h.info.refresh_hz + 0.5f);
      }
      // As the SteamVR driver's FamilyOf: a PICO may report its model number only ("A8110").
      std::string model(h.info.name, strnlen(h.info.name, sizeof h.info.name));
      for (char& c : model) c = char(std::tolower(uint8_t(c)));
      pico_ = true;
      for (const char* other : {"quest", "oculus", "meta", "vive", "htc"})
        if (model.find(other) != std::string::npos) pico_ = false;
      sh_->headset.Write(h);
      sh_->connected.store(1, std::memory_order_release);
      char b[160];
      std::snprintf(b, sizeof b, "runtime: headset %.32s, %.0f Hz, rendering %dx%d per eye", h.info.name,
                    h.info.refresh_hz, o_.eye_size, o_.eye_size);
      Log(b);
      resend_ = true;
      break;
    }
    case nlp::kTracking:
      if (size >= sizeof(nlp::Tracking)) {
        const auto at = std::chrono::steady_clock::now();
        nlp::Tracking t;
        std::memcpy(&t, data, sizeof t);
        for (int side = 0; side < 2; side++) {
          // Not below 0: there is nothing left to take back from the pose the headset sent.
          newlink::PredictController(t.hand[side], std::max(0.0f, latency_ms_ + controller_prediction_ms_) / 1000);
          if (pico_) newlink::PicoGripToTouch(t.hand[side], side == 1);
        }
        sh_->tracking.Write(t);
        SetEvent(tracking_event_);
        std::lock_guard<std::mutex> l(live_mu_);
        arrivals_[arrival_++ % arrivals_.size()] = {t.time, at};
      }
      break;
    case nlp::kStats: {
      nlp::Stats s;
      if (nlp::ReadStats(data, size, &s)) OnStats(s);
      break;
    }
    case nlp::kHands:
      if (size >= sizeof(nlp::Hands)) {
        nlp::Hands h;
        std::memcpy(&h, data, sizeof h);
        sh_->hands.Write(h);
      }
      break;
    case nlp::kGaze:
      if (size >= sizeof(nlp::Gaze)) {
        nlp::Gaze g;
        std::memcpy(&g, data, sizeof g);
        sh_->gaze.Write(g);
      }
      break;
    case nlp::kKeyFrameRequest: key_ = true; break;
    case nlp::kMicrophone: {   // to the virtual audio cable, which games record as a microphone
      // shortcut: the headset menu's and the audio tab's microphone volume and mute are not applied here (the
      // SteamVR driver's are); the Library's own settings could carry them.
      const std::vector<int16_t> st = MicStereo(data, size);
      if (!st.empty()) mic_.Push(st.data(), st.size() / 2);
      break;
    }
    default: break;
  }
}

// Once a second.
void RuntimeStream::OnStats(const nlp::Stats& s) {
  float latency = 0;
  {
    std::lock_guard<std::mutex> l(live_mu_);
    // The headset measures this latency but does not send it: the way there and back, the PC, the decoder and the wait
    // for the display. More than 60 ms ahead, a controller would overshoot more than it lags.
    if (on_pc_n_ && s.frames_shown) latency = float(on_pc_ms_ / on_pc_n_) + rtt_ms_ + s.decode_ms + s.slack_avg_ms;
    on_pc_ms_ = on_pc_n_ = 0;
  }
  latency_ms_ = std::clamp(latency, 0.0f, 60.0f);
  const bool drain = drain_.OnStats(s.slack_min_ms, 1000.0 / fps_, SteadyMs());
  if (drain) leave_out_ = true;
  if (!s.frames_shown || (!drain && GetTickCount64() - stats_logged_ < 10000)) return;
  stats_logged_ = GetTickCount64();
  char b[240];
  std::snprintf(b, sizeof b, "runtime: headset: shown %u, replaced %u, decode %.1f ms, wait min %.1f avg %.1f ms, %.0f Mb/s, "
                "latency about %.0f ms%s", s.frames_shown, s.frames_replaced, s.decode_ms, s.slack_min_ms, s.slack_avg_ms,
                s.network_kbps / 1000, latency, drain ? "; a picture always waits there: one left out" : "");
  Log(b);
}

// The encoders first: they know the textures by their addresses.
void RuntimeStream::DropTextures() {
  for (int e = 0; e < 2; e++) {
    enc_[e].reset();
    copy_[e].Reset();
    taken_[e] = nullptr;
  }
  opened_.clear();
}

bool RuntimeStream::TakeFrame(nlr::Slot* meta) {
  const uint64_t latest = sh_->latest.load(std::memory_order_acquire);
  const uint64_t frame = nlr::LatestFrame(latest);
  const int s = nlr::LatestSlot(latest);
  if (!latest || frame == last_frame_ || s >= nlr::kSlots) return false;
  // The slot's handles may only be read while holding its mutexes, but the mutexes come from the handles: the handles
  // of a slot only change when the runtime makes new textures, and an outdated handle simply fails to be acquired.
  const nlr::Slot& slot = sh_->slots[s];
  const uint64_t handles[2] = {slot.texture[0], slot.texture[1]};
  if ((!opened_.count(handles[0]) || !opened_.count(handles[1])) && opened_.size() >= 2 * nlr::kSlots)
    DropTextures();   // the runtime made new ones
  for (int e = 0; e < 2; e++) {
    Picture& p = opened_[handles[e]];
    if (!p.mutex && (FAILED(device_->OpenSharedResource(reinterpret_cast<HANDLE>(uintptr_t(handles[e])),
                                                        IID_PPV_ARGS(&p.texture))) ||
                     FAILED(p.texture.As(&p.mutex)))) {
      opened_.erase(handles[e]);
      last_frame_ = frame;
      return false;
    }
    taken_[e] = &p;
  }
  const auto acquire = [&](int e) {
    const HRESULT hr = taken_[e]->mutex->AcquireSync(nlr::kKeyReady, 50);
    if (hr == WAIT_ABANDONED) taken_[e]->mutex->ReleaseSync(nlr::kKeyReady);   // the runtime makes new ones then
    return hr == S_OK;
  };
  if (!acquire(0)) return false;
  if (!acquire(1)) {
    taken_[0]->mutex->ReleaseSync(nlr::kKeyReady);
    return false;
  }
  *meta = slot;
  if (meta->frame != frame || meta->texture[0] != handles[0] || meta->texture[1] != handles[1]) {
    // The runtime has already started another picture there, which is not finished: it will announce it.
    ReleaseFrame(nlr::kKeyReady);
    return false;
  }
  std::lock_guard<std::mutex> l(live_mu_);
  live_.taken++;
  if (last_frame_ && frame > last_frame_) live_.skipped += frame - last_frame_ - 1;
  last_frame_ = frame;
  return true;
}

void RuntimeStream::ReleaseFrame(UINT64 key) {
  taken_[1]->mutex->ReleaseSync(key);
  taken_[0]->mutex->ReleaseSync(key);
}

// The SteamVR driver's automatic choice (stream/driver/server.cpp, CreateEncoder): NVENC on NVIDIA GPUs, else Media
// Foundation, which takes twice as long there for two eyes.
std::unique_ptr<newlink::VideoEncoder> RuntimeStream::CreateEncoder(const newlink::EncoderConfig& ec, std::string* err) {
  if (newlink::NvencEncoder::IsNvidia(device_.Get())) {
    auto nv = std::make_unique<newlink::NvencEncoder>();
    if (nv->Init(device_.Get(), ec, err)) return nv;
    Log("runtime: NVENC failed (" + *err + "), Media Foundation is used instead");
  }
  auto mf = std::make_unique<newlink::MfEncoder>();
  if (mf->Init(device_.Get(), ec, err)) return mf;
  return nullptr;
}

bool RuntimeStream::EnsureEncoders(const nlr::Slot& meta) {
  const int fps = fps_;
  if (enc_size_ != meta.size || enc_fps_ != fps) {
    for (int e = 0; e < 2; e++) {
      enc_[e].reset();
      copy_[e].Reset();
    }
  }
  if (!enc_[0] || !enc_[1]) {
    newlink::EncoderConfig ec;
    ec.width = ec.height = int(meta.size);
    ec.fps = fps;
    ec.bitrate_kbps = o_.bitrate_kbps;
    ec.hevc = true;
    ec.min_qp = 10;   // as the SteamVR driver: a still view otherwise makes frames the headset decodes too slowly
    std::string err;
    for (int e = 0; e < 2; e++) {
      if (!(enc_[e] = CreateEncoder(ec, &err))) {
        Log("runtime: encoder: " + err);
        return false;
      }
    }
    enc_size_ = meta.size;
    enc_fps_ = fps;
    enc_kbps_ = o_.bitrate_kbps;
    if (!dynamic_cast<newlink::NvencEncoder*>(enc_[0].get())) direct_ = false;
    key_ = true;
    Log("runtime: game pictures encoded at " + std::to_string(meta.size) + " with " + enc_[0]->name());
    std::lock_guard<std::mutex> l(live_mu_);
    encoder_name_ = enc_[0]->name();
  }
  if (!direct_ && !copy_[1]) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = meta.size;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    for (auto& copy : copy_)
      if (FAILED(device_->CreateTexture2D(&td, nullptr, copy.ReleaseAndGetAddressOf()))) return false;
  }
  return true;
}

// As the SteamVR driver (server.cpp, SampleRate). The encoders are idle here.
bool RuntimeStream::AdaptBitrate() {
  const newlink::TcpSample q = link_.SampleQueue();
  if (!q.ok) return true;
  if (q.written < rate_written_ || !rate_written_) rate_.Reset(o_.bitrate_kbps, SteadyMs());   // a new connection
  rate_written_ = std::max<uint64_t>(q.written, 1);
  const int before = rate_.kbps();
  rate_.OnSample(q.unacked, q.written, SteadyMs());
  const int kbps = rate_.kbps();
  if (before == rate_.max_kbps() && kbps < before)
    Log("runtime: the network is slower than the video: " + std::to_string(kbps * 2 / 1000) + " Mb/s from now on");
  else if (before < kbps && kbps == rate_.max_kbps())
    Log("runtime: the network keeps up again: back to " + std::to_string(kbps * 2 / 1000) + " Mb/s");
  if (kbps != enc_kbps_) {
    for (auto& enc : enc_) enc->SetBitrate(kbps);
    enc_kbps_ = kbps;
  }
  std::lock_guard<std::mutex> l(live_mu_);
  queue_ms_ = rate_.standing_ms();
  rtt_ms_ = q.rtt_us / 1000.0f;
  rate_kbps_ = kbps;
  const bool skip = rate_.skip() || q.stalled;
  if (skip) live_.skipped_network++;
  return !skip;
}

void RuntimeStream::EncodeFrame(const nlr::Slot& meta) {
  const bool key = key_.exchange(false);
  const auto t0 = std::chrono::steady_clock::now();
  for (int e = 0; e < 2; e++) {
    nv12_[e] = taken_[e]->texture.Get();
    if (!direct_) {
      ctx_->CopyResource(copy_[e].Get(), nv12_[e]);
      nv12_[e] = copy_[e].Get();
    }
    nlp::VideoHeader& vh = header_[e];
    vh = {};
    vh.eye = uint8_t(e);
    vh.flags = key ? 1 : 0;
    vh.frame = frame_;
    std::memcpy(vh.pose, meta.pose, sizeof vh.pose);
    vh.pose_time = meta.pose_time;
  }
  if (!direct_) ReleaseFrame(nlr::kKeyFree);
  SetEvent(right_go_);
  EncodeEye(0);
  const auto left_sent = std::chrono::steady_clock::now();
  WaitForSingleObject(right_done_, INFINITE);
  if (direct_) {
    // An encoder that failed may still be reading the texture: it goes first.
    if (out_[0].empty() || out_[1].empty())
      for (auto& enc : enc_) enc.reset();
    ReleaseFrame(nlr::kKeyFree);
  }
  frame_++;   // even if one eye failed: the other one's picture is gone with this number
  if (out_[0].empty() || out_[1].empty()) {
    key_ = true;
    if (direct_) Log("runtime: the encoder refused a picture, it gets copies from now on");
    direct_ = false;
    return;
  }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::lock_guard<std::mutex> l(live_mu_);
  live_.encoded++;
  live_.enc_ms_sum += ms;
  live_.enc_ms_max = std::max(live_.enc_ms_max, ms);
  live_.bytes += out_[0].size() + out_[1].size();
  for (const Arrival& a : arrivals_) {
    if (a.pose_time != meta.pose_time) continue;
    on_pc_ms_ += std::chrono::duration<double, std::milli>(left_sent - a.at).count();
    on_pc_n_++;
    break;
  }
}

void RuntimeStream::EncodeEye(int e) {
  if (!enc_[e]->Encode(nv12_[e], int64_t(frame_) * 10000000 / enc_fps_, header_[e].flags & 1, out_[e])) {
    out_[e].clear();
    return;
  }
  link_.SendVideo(header_[e], out_[e].data(), out_[e].size());
}

void RuntimeStream::RightEyeLoop() {
  newlink::SetStreamingThread(THREAD_PRIORITY_HIGHEST, L"NewLink encoder (right eye)");
  while (WaitForSingleObject(right_go_, INFINITE) == WAIT_OBJECT_0 && !stop_) {
    EncodeEye(1);
    SetEvent(right_done_);
  }
  SetEvent(right_done_);   // the frame thread may have just handed over a last picture
}

void RuntimeStream::FrameLoop() {
  newlink::SetStreamingThread(THREAD_PRIORITY_HIGHEST, L"NewLink runtime (left eye)");
  uint32_t client = 0;
  while (!stop_) {
    WaitForSingleObject(frame_event_, 100);
    const uint32_t pid = sh_->client_pid.load();
    if (pid != client) DropTextures();
    client = pid;
    nlr::Slot meta;
    if (!connected_ || !TakeFrame(&meta)) continue;
    if (EnsureEncoders(meta) && AdaptBitrate() && !leave_out_.exchange(false)) EncodeFrame(meta);
    else ReleaseFrame(nlr::kKeyFree);
  }
  DropTextures();
}

namespace {
std::string JsonText(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (uint8_t(c) >= 0x20) o += c;
  }
  return o;
}
}  // namespace

// %LOCALAPPDATA%\NewLink\runtime-live.json, replaced once a second: the stream as this server sees it, in the format of
// the SteamVR driver's driver-live.json (stream/driver/server.cpp, WriteDriverLive), plus "source" and "game". The VR
// Performance Logger reads it (ImRyuma/VRPL, src/Streamers/NewLinkStreamer.cs) and records a session while "game" is set.
void RuntimeStream::WriteLive() {
  const ULONGLONG now = GetTickCount64();
  if (!live_at_) live_at_ = now;
  if (now - live_at_ < 1000) return;
  const double secs = (now - live_at_) / 1000.0;
  live_at_ = now;
  std::string game;
  if (const DWORD pid = sh_->client_pid.load()) {
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
      char path[MAX_PATH];
      DWORD n = MAX_PATH;
      if (QueryFullProcessImageNameA(h, 0, path, &n)) {
        game = path;
        game = game.substr(game.find_last_of("\\/") + 1);
        if (game.size() > 4 && _stricmp(game.c_str() + game.size() - 4, ".exe") == 0) game.resize(game.size() - 4);
      }
      CloseHandle(h);
    }
  }
  const bool streaming = connected_ && !game.empty();
  Live live;
  std::string encoder;
  float queue_ms, rtt_ms;
  int kbps;
  {
    std::lock_guard<std::mutex> l(live_mu_);
    std::swap(live, live_);
    encoder = encoder_name_;
    queue_ms = queue_ms_;
    rtt_ms = rtt_ms_;
    kbps = rate_kbps_ ? rate_kbps_ : o_.bitrate_kbps;
  }
  if (streaming) {
    nlp::Performance p{float(live.taken / secs), live.encoded ? float(live.enc_ms_sum / live.encoded) : 0.0f,
                       rtt_ms / 2 + queue_ms, kbps * 2 / 1000.0f, {}};
    std::snprintf(p.encoder, sizeof p.encoder, "%s", encoder.c_str());
    link_.Send(nlp::kPerformance, &p, sizeof p);
  }
  char b[1536];
  std::snprintf(b, sizeof b,
                "{\"source\":\"openxr\",\"game\":\"%s\",\"streaming\":%d,\"presented_fps\":%.1f,\"encoded_fps\":%.1f,"
                "\"encode_ms_avg\":%.2f,\"encode_ms_max\":%.2f,\"frame_kb\":%.1f,\"sent_kbps\":%.0f,\"target_kbps\":%d,"
                "\"waited\":0,\"skipped_busy\":%llu,\"skipped_network\":%d,\"queue_ms\":%.1f,\"rtt_ms\":%.1f,"
                "\"latency_ms\":%.1f,\"render_px\":%d,"
                "\"encode_px\":%d,\"fps\":%d,\"codec\":\"hevc\",\"foveated\":0,\"gpu\":\"%s\",\"encoder\":\"%s\",\"error\":\"\"}\n",
                JsonText(game).c_str(), streaming ? 1 : 0, live.taken / secs, live.encoded / secs,
                live.encoded ? live.enc_ms_sum / live.encoded : 0.0, live.enc_ms_max,
                live.encoded ? live.bytes / 2.0 / 1024.0 / live.encoded : 0.0,   // per eye, as the driver's
                live.bytes * 8.0 / 1000.0 / secs, kbps * 2, (unsigned long long)live.skipped, live.skipped_network,
                queue_ms, rtt_ms, latency_ms_.load(), o_.eye_size, o_.encode_size, fps_.load(),
                JsonText(gpu_name_).c_str(), JsonText(encoder).c_str());
  const char* local = std::getenv("LOCALAPPDATA");
  if (!local) return;
  const std::string dir = std::string(local) + "\\NewLink\\";
  CreateDirectoryA(dir.c_str(), nullptr);
  const std::string tmp = dir + "runtime-live.tmp", path = dir + "runtime-live.json";
  if (FILE* f = std::fopen(tmp.c_str(), "wb")) {   // written aside and moved over it: a reader never gets half a file
    const bool ok = std::fputs(b, f) >= 0;
    if (std::fclose(f) == 0 && ok) MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
  }
}

void RuntimeStream::ForwardHaptics() {
  for (int side = 0; side < 2; side++) {
    const uint32_t seq = sh_->haptics[side].seq.load(std::memory_order_acquire);
    nlp::Haptics h;
    if (seq == haptic_seq_[side] || !sh_->haptics[side].Read(&h)) continue;
    haptic_seq_[side] = seq;
    if (connected_) link_.Send(nlp::kHaptics, &h, sizeof h);
  }
}

int RuntimeStream::Run() {
  if (!CreateDevice()) return 1;
  if (!CreateShared()) { Log("runtime: cannot create the shared memory"); return 1; }
  right_go_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  right_done_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!right_go_ || !right_done_) return 1;
  right_ = std::thread([this] { RightEyeLoop(); });
  frames_ = std::thread([this] { FrameLoop(); });
  newlink::SetStreamingThread(THREAD_PRIORITY_ABOVE_NORMAL, L"NewLink runtime");
  timeBeginPeriod(1);   // the short sleep of the loop below lasts up to 15.6 ms otherwise
  link_.set_udp_video(o_.udp_video);
  link_.on_log([](const std::string& m) { Log("link: " + m); });
  link_.on_message([this](uint8_t t, const uint8_t* d, size_t n) { OnMessage(t, d, n); });
  link_.on_connection([this](bool up) {
    connected_ = up;
    if (!up) sh_->connected.store(0);
    else resend_ = true;
  });
  if (!link_.Start()) { Log("runtime: network unavailable"); return 1; }
  mic_name_ = newlink::MicDevice(o_.mic, o_.audio);
  audio_.SetMicDevice(mic_name_);
  if (o_.audio != "off")
    audio_.Start(o_.audio, [this](const int16_t* pcm, size_t frames) {
      if (!connected_) return;
      std::vector<uint8_t> m(sizeof(nlp::AudioHeader) + frames * 4);
      nlp::AudioHeader h{audio_seq_++, 2, uint16_t(frames)};
      std::memcpy(m.data(), &h, sizeof h);
      std::memcpy(m.data() + sizeof h, pcm, frames * 4);
      link_.Send(nlp::kAudio, m.data(), m.size());
    }, Log);
  if (!mic_name_.empty()) mic_.Start(mic_name_, Log);
  Log("runtime: headset microphone " + (mic_name_.empty() ? std::string("off (no virtual audio cable)") : "to " + mic_name_));
  HANDLE parent = o_.parent ? OpenProcess(SYNCHRONIZE, FALSE, o_.parent) : nullptr;
  Log("runtime: waiting for the headset and for OpenXR games (XR_RUNTIME_JSON = newlink-openxr.json)");
  uint32_t client = 0;
  ULONGLONG pid_checked = 0, settings_read = 0;
  while (true) {
    if (parent && WaitForSingleObject(parent, 0) == WAIT_OBJECT_0) { Log("runtime: NewLink closed"); break; }
    sh_->server_alive.store(GetTickCount64(), std::memory_order_release);
    uint32_t pid = sh_->client_pid.load();
    // A game that crashed or was killed never says it left: checked twice a second.
    if (pid && GetTickCount64() - pid_checked >= 500) {
      pid_checked = GetTickCount64();
      HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
      const bool gone = !h || WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
      if (h) CloseHandle(h);
      if (gone && sh_->client_pid.compare_exchange_strong(pid, 0)) pid = 0;
    }
    if (GetTickCount64() - settings_read >= 500) {
      settings_read = GetTickCount64();
      const int ms = std::clamp(LiveSetting(LiveSettings(), "controllerPrediction", controller_prediction_ms_),
                                -newlink::kMaxControllerPredictionMs, newlink::kMaxControllerPredictionMs);
      if (controller_prediction_ms_.exchange(ms) != ms) Log("runtime: controller prediction " + std::to_string(ms) + " ms");
    }
    if (pid != client) {
      client = pid;
      Log(pid ? "runtime: game connected (pid " + std::to_string(pid) + ")" : std::string("runtime: game left"));
      resend_ = true;   // the picture size, or none (SendConfig)
    }
    if (resend_.exchange(false) && connected_) SendConfig();
    const uint32_t wanted = pid ? sh_->wanted_tracking.load() & (nlp::kTrackHands | nlp::kTrackGaze) : 0;
    if (wanted != tracking_) {   // the game started (or stopped) using hand or eye tracking
      tracking_ = wanted;
      if (connected_) link_.Send(nlp::kTrackingRequest, &tracking_, sizeof tracking_);
      Log("runtime: tracking asked from the headset: " + std::to_string(tracking_));
    }
    ForwardHaptics();
    WriteLive();
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
  }
  audio_.Stop();
  mic_.Stop();
  link_.Stop();
  if (parent) CloseHandle(parent);
  return 0;
}

}  // namespace

std::string LiveSettings() {
  char dir[MAX_PATH] = "";
  const DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", dir, MAX_PATH);
  if (!n || n >= MAX_PATH) return "";
  FILE* f = std::fopen((std::string(dir) + "\\NewLink\\stream-live.txt").c_str(), "rb");
  if (!f) return "";
  char buf[4096];
  const std::string text(buf, std::fread(buf, 1, sizeof buf, f));
  std::fclose(f);
  return text;
}

int LiveSetting(const std::string& text, const std::string& key, int missing) {
  const std::string lines = "\n" + text;
  const size_t at = lines.find("\n" + key + "=");
  return at == std::string::npos ? missing : std::atoi(lines.c_str() + at + key.size() + 2);
}

std::vector<int16_t> MicStereo(const uint8_t* data, size_t size) {
  std::vector<int16_t> st;
  if (size < sizeof(nlp::AudioHeader)) return st;
  nlp::AudioHeader h;
  std::memcpy(&h, data, sizeof h);
  if (h.channels != 1 && h.channels != 2) return st;
  const size_t frames = (size - sizeof h) / (2 * size_t(h.channels));
  st.resize(frames * 2);
  if (h.channels == 2) {
    std::memcpy(st.data(), data + sizeof h, frames * 4);
  } else {
    for (size_t i = 0; i < frames; i++) {
      std::memcpy(&st[i * 2], data + sizeof h + i * 2, 2);
      st[i * 2 + 1] = st[i * 2];
    }
  }
  return st;
}

int RunRuntimeStream(const RuntimeStreamOptions& o) {
  RuntimeStream r(o);
  return r.Run();
}
