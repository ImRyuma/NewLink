// NewLink streaming server: finds the headset, keeps the link up, encodes the eye images and turns the headset's
// tracking and controller events into plain structures for the SteamVR devices.
#pragma once
#include <d3d11_4.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../src/audio.h"
#include "../src/encoder_mf.h"
#include "../src/video_encoder.h"
#include "../src/fovea.h"
#include "../src/frame_pacer.h"
#include "../src/newlink_link.h"
#include "../src/thread_qos.h"
#include "../src/nl_protocol.h"
#include "bitrate_calibration.h"
#include "frame_budget.h"
#include "hand_tracked.h"
#include "rate_control.h"

namespace newlink {

// The PC app's superResolution setting ("ngsr", "gsr", "off") as StreamConfig.super_resolution; anything else: the
// headset's default (NGSR).
inline uint32_t SuperResolutionOf(const std::string& v) {
  return v == "off" ? nlp::kSrOff : v == "gsr" ? nlp::kSrGsr : v == "ngsr" ? nlp::kSrNgsr : nlp::kSrDefault;
}
inline uint32_t FingerRangeOf(const std::string& v) { return v == "controller" ? nlp::kFingersOnController : nlp::kFingersNatural; }

struct ServerSettings {
  bool frame_sync = true;    // lock the SteamVR vsync to the headset frames (off: steady PC clock)
  uint32_t video_buffer = 1; // StreamConfig.video_buffer, changed live
  std::string headset_host;  // empty: headset_address(), else the headset's discovery broadcast
  // The headset's address as the NewLink PC app knows it (session.txt), "" when none; asked before each connection.
  std::function<std::string()> headset_address;
  int eye_size = 1472;       // rendered size per eye (and shown size in the headset)
  int encode_size = 0;       // encoded size per eye, smaller than eye_size: the headset upscales (0: eye_size)
  int EncodeSize() const { return encode_size > 0 && encode_size < eye_size ? encode_size : eye_size; }
  // Edge compression when encoding below eye_size (nl_protocol.h, EdgeWarp), NewLink headset app only: density at the
  // border relative to the centre (0: plain scaling), and percent of the picture kept at the centre's density (0: as
  // much as keeps the centre exactly 1:1 with the render, the sharpest; at least 10 %).
  int warp_center_pct = 0, warp_edge_pct = 25;
  // Foveated encoder (setting foveaGaze; fovea.h): a disc at full resolution where the eyes look (Gaze messages), the rest
  // at a low one, in place of edge compression. The disc's width and the rest's resolution, percent of the view's.
  bool fovea = false;
  int fovea_zone = 30, fovea_outside = 40;
  bool fovea_show = false;   // setting foveaShow: a green ring in the picture around the disc. Changed live.
  nlp::EdgeWarp Warp() const {
    if (EncodeSize() >= eye_size || warp_edge_pct <= 0) return {};
    const float r = float(EncodeSize()) / float(eye_size), e = warp_edge_pct / 100.0f;
    float c = warp_center_pct > 0 ? warp_center_pct / 100.0f : nlp::EdgeWarp::CenterForOneToOne(e, r);
    if (c < 0.1f) c = 0.1f;
    return nlp::EdgeWarp::Make(c, e, r);
  }
  uint32_t color_mode = nlp::kColorNatural;   // NewLink headset app only
  // Sharpening, 0..100 (-1: none set): done on the PC before encoding, like PICO's own streaming, so that the
  // compression artefacts are not sharpened too (in the headset they sparkled in detailed areas). NewLink headset app
  // only; the headset is then told not to sharpen.
  int sharpen_pct = -1;
  uint32_t super_resolution = 0;   // nlp::SuperResolution for PICO headsets (superResolution: ngsr, gsr, off)
  int saturation_pct = 0;    // saturated colour mode, NewLink headset app: HSV saturation factor in percent (0: 140)
  int fps = 90;
  bool space_warp = false;   // spaceWarp: the headset makes every other frame, where it can; changed live
  int bitrate_kbps = 60000;  // per eye; with adaptive_bitrate, the most it goes to
  bool adaptive_bitrate = true;  // RateController follows the network, changed live
  bool udp_video = false;    // video over UDP when the headset app can (udp_video.h)
  bool hevc = true;
  // Lowest encoder quantizer (encoderMinQp, 0: the encoder's own). At a constant bitrate a still picture gets every
  // bit, down to quantizers near 0: frames of near-lossless noise that the PICO 4 Pro took 20 to 30 ms to decode
  // instead of 4 (two frames of latency). QP 10 halves those frames and looks the same.
  int min_qp = 10;
  int gpu_priority = 7;      // IDXGIDevice::SetGPUThreadPriority of the driver's device (-7..7, 0: Windows' default)
  // Rendered field of view = display field of view widened by this factor on each edge's tangent, so that the
  // reprojected picture still covers the display when the head turns fast (setting fovMarginPercent). Each percent
  // costs about a percent of sharpness: the same pixels cover a wider view (5 % measured 5 % softer on 2026-12-03).
  // Off by default, like PICO Connect: 5 % only covers about 1.4 degrees at the edge, little against a fast turn.
  float fov_margin = 1.0f;
  bool ten_bit = true;   // HEVC Main10 (smoother dark gradients); 8-bit when the encoder refuses it
  // Video encoder (encoderApi): "auto" (NVIDIA's own API, NVENC, on NVIDIA GPUs, else Media Foundation), "nvenc",
  // "d3d12" (Direct3D 12 video encoding, any vendor) or "mf". Any of them falls back to Media Foundation when it fails.
  std::string encoder_api = "auto";
  // Encoders with a QP map (NVENC; D3D12, HEVC only): quantizer offset of the sharp zone (encoderZoneQp) and of the
  // picture's borders (encoderEdgeQp). Negative: more detail. Both 0: the same quality everywhere.
  int zone_qp = -3, edge_qp = 3;
  int nvenc_preset = 1;   // EncoderConfig::nvenc_preset (setting encoderPreset)
  std::string audio_device;  // PC sound for the headset (AudioCapture): "" automatic, "off" none, else output names
                             // separated by '|'
  bool mic_boost_compensation = true;  // takes off the boost of a virtual cable's recording side (AudioPlayback)
  bool mic_noise_suppression = true;  // NewLink app: the headset's noise suppressor (its echo canceller always runs)
  std::string mic_device;    // output device that plays the headset microphone: "" finds a virtual cable, "off" none
  int headset_volume_pct = 100;  // PC sound sent to the headset, percent
  int mic_volume_pct = 100;      // headset microphone played to Windows, percent (up to 200: louder)
  bool mic_enabled = true;       // the headset microphone goes to the PC (shared with the headset menu)
  // Face and body tracking asked from the NewLink headset app (nlp::TrackingFlags). The face goes to VRCFaceTracking
  // in PICO's face packet layout: 896-byte packets on 127.0.0.1:face_port, behind a 16-byte header when
  // face_header (protocol 2, port 29765) or bare (protocol 1, port 29763).
  uint32_t tracking = 0;
  uint32_t face_flags = 0;    // the face part of `tracking` (kTrackFace, kTrackEyes): what goes to VRCFaceTracking
  bool hand_tracking = false; // a controller put down is replaced by the tracked hand (kTrackHands in `tracking`)
  int hand_smoothing_pct = 30;  // HandSmoother strength, changed live
  int controller_prediction_ms = 0;  // added to SteamVR's own prediction of the controllers, changed live
  uint32_t finger_range = 0;    // nlp::FingerRange, the fingers around held controllers (kTrackCapsense), changed live
  bool separate_ring = true;    // SeparateRing on the tracked hands, changed live
  int face_port = 29763;
  bool face_header = false;
};

struct TrackedPose {
  bool valid = false;
  float q[4] = {0, 0, 0, 1};  // x y z w
  float p[3] = {0, 0, 0};
  float lin_vel[3] = {0, 0, 0}, ang_vel[3] = {0, 0, 0};
  int64_t timestamp_ns = 0;  // headset clock
};

struct ControllerInput {
  bool active = false;
  uint32_t buttons = 0;  // stock app: PICO bitmask; NewLink app: nlp::Button bits (see driver.cpp)
  float joy_x = 0, joy_y = 0, trigger = 0, grip = 0;
};

struct Fov {
  // Tangents, up positive and down negative. Default: PICO 4 (1.2795 x a 5 % margin), replaced at start by the last
  // headset's (setting "headsetFov"). SteamVR asks for the projection when it starts, before the headset app has
  // connected; another headset's is pushed to it (SetDisplayProjectionRaw), which apps already running may ignore.
  float left = -1.3435f, right = 1.3435f, up = 1.3435f, down = -1.3435f;
};

// Strength of the PC's sharpening before encoding, in percent (0: off): the setting sharpenPercent, else what the
// headset's menu chose. Its "Auto" (kInfoSharpenOnPc, PICO's super resolution) is full strength, but only when the
// setting was never set: 0 there means off.
constexpr int kSharpenAuto = -1;
constexpr int SharpenOf(int setting, int headset) {
  return setting > 0 ? setting : headset != kSharpenAuto ? headset : setting < 0 ? 100 : 0;
}
static_assert(SharpenOf(0, kSharpenAuto) == 0 && SharpenOf(-1, kSharpenAuto) == 100 && SharpenOf(50, kSharpenAuto) == 50 &&
              SharpenOf(0, 70) == 70 && SharpenOf(-1, 0) == 0);

class StreamServer {
 public:
  using LogFn = std::function<void(const std::string&)>;
  explicit StreamServer(ServerSettings s, LogFn log);
  ~StreamServer();

  void Start();
  void Stop();
  bool streaming() const;

  // Latest tracking (thread-safe copies).
  TrackedPose head() const;
  TrackedPose controller_pose(int side) const;  // 0 left, 1 right
  ControllerInput controller_input(int side) const;
  nlp::Battery battery() const;   // the headset's and the controllers', -1 while unknown
  Fov fov(int eye) const;
  // The projection SteamVR actually renders with (GetProjectionRaw, then each frame's own projection): sent to the
  // headset with the stream, which shows the picture with exactly that field of view.
  void SetRenderFov(int eye, const Fov& f);
  // The display's field of view before any headset has reported (the last headset's, kept in the settings).
  void SetDisplayFov(int eye, const Fov& f);
  // ServerSettings::fov_margin.
  float fov_margin() const { return s_.fov_margin; }
  float ipd() const;
  // The headset model the NewLink app reports (HeadsetInfo.name, e.g. "PICO 4 Pro"), empty until a headset has
  // reported; headset_generation() changes each time a headset reports, so the driver can switch the devices it
  // shows to that headset (driver.cpp, Provider::RunFrame).
  std::string headset_model() const;
  uint64_t headset_generation() const { return headset_gen_.load(); }
  uint64_t tracking_generation() const { return tracking_gen_.load(); }
  // Waits up to ms for a tracking update newer than `seen`; returns the current generation.
  uint64_t WaitTracking(uint64_t seen, int ms) const;
  // Drops the cached views of the applications' textures (they keep the textures alive): when a texture set goes.
  void ForgetViews();
  // Body joint j (nlp::kBodyJoints, XR_BD_body_tracking order) from the NewLink headset app; not valid when the
  // headset sends none or has not for a while.
  TrackedPose body_joint(int j) const;
  // Hand mode: hand tracking is on and the headset tracks this hand, which it does only while that controller is put
  // down (PICO tracks either, and keeps reporting the set-down controller's pose as valid). Then
  // *device is the pose SteamVR gets for the controller (a grip pose made from the palm, as a controller held there)
  // and joints[kTrackedHandJoints] the hand's joints.
  bool hand_mode(int side, TrackedPose* device, HandJointPose* joints) const;
  // The fingers around a held controller, from its touch sensors (nlp::kFingers): the joints, and the pose SteamVR has
  // for the controller in the same space (its grip's). False: the headset gives none, now or ever.
  bool controller_fingers(int side, TrackedPose* device, HandJointPose* joints) const;
  // The hand devices exist (made when SteamVR starts with hand tracking on): without them there is no hand mode.
  void set_hand_devices(bool on) { hand_devices_ = on; }
  // The body points NewLink last asked for while SteamVR runs ("waist,knees", empty: none; ApplyLive), and a count
  // that changes with them: the driver then adds the trackers it lacks and switches off the others.
  std::string body_trackers() const { std::lock_guard<std::mutex> g(body_mu_); return body_trackers_; }
  uint64_t body_generation() const { return body_gen_.load(); }
  bool separate_ring() const { return separate_ring_; }

  // Encodes and sends one stereo frame. eye[i] are textures on device(), bounds in UV. The pose is the head pose
  // the frame was rendered with (as given to SteamVR); the server maps it back to the headset's own pose sample.
  ID3D11Device* device() const { return device_.Get(); }
  ID3D11DeviceContext* context() const { return ctx_.Get(); }
  struct FrameLayer {
    ID3D11Texture2D* tex[2] = {nullptr, nullptr};
    float bounds[2][4] = {};  // u min, u max, v min, v max
  };
  bool SubmitFrame(const FrameLayer* layers, int count, const TrackedPose& render_pose);

  void Haptic(int side, float amplitude, float duration_s, float frequency);

  // The SteamVR vsync follows the headset's frames (frameSync, changed live).
  bool frame_sync() const { return frame_sync_; }
  FramePacer& pacer() { return pacer_; }
  int64_t frame_period_ns() const { return frame_period_ns_.load(); }
  // Space warp at work: the headset asks for half of its display's rate and makes the other frames (kSpaceWarp).
  bool half_rate() const { return space_warp_ && frame_period_ns_ > 1'500'000'000LL / std::max(1, s_.fps); }

 private:
  // NewLink headset app: the NewLink app on the PC stops the stream when the user closes it with "close everything",
  // by creating StopFlagPath(); SteamVR stays open and the stream comes back once the file is gone (NewLink deletes
  // it when it starts again).
  // It also watches LiveSettingsPath(), where NewLink writes the stream settings it changes while SteamVR runs: the
  // colour mode, the saturation and the sharpening strength apply at once (ApplyLive); the others wait for SteamVR to
  // restart, which reads them from its settings.
  void StopFlagLoop();
  static std::string StopFlagPath();
  static std::string LiveSettingsPath();
  void ApplyLive(const std::string& text);
  // A new encoded size or edge compression from the app (ApplyLive), applied by SubmitFrame once neither encoder is
  // busy: the eye pipelines are rebuilt at the new size and the headset gets the new StreamConfig.
  void ApplyPendingResize();
  void EncoderThread(int eye);
  void OnAppMessage(uint8_t type, const uint8_t* data, size_t size);
  void SendStreamConfig();
  void SendFingerRange();
  bool InitGpu(std::string* err);
  void CheckEncoder();
  // The encoder the settings ask for, or Media Foundation when it fails (why: *note). Null when none starts (*err).
  std::unique_ptr<VideoEncoder> CreateEncoder(const EncoderConfig& ec, std::string* err, std::string* note);
  // Whether frames get a sharp zone in the encoder's QP map.
  bool ZoneQp(const VideoEncoder& e) const { return e.HasQualityZone() && (s_.zone_qp != 0 || s_.edge_qp != 0); }
  void SetEncoderStatus(const std::string& name, const std::string& error);
  bool EnsureEyePipeline(int eye, std::string* err);
  bool InitCompositor(std::string* err);
  ID3D11ShaderResourceView* ViewOf(ID3D11Texture2D* t, bool* linear);
  void MaybeSnapshot();
  void Log(const std::string& s) { if (log_) log_(s); }

  ServerSettings s_;
  LogFn log_;
  std::atomic<bool> running_{false};
  std::thread stop_flag_thread_;
  std::unique_ptr<NewLinkLink> app_;          // NewLink headset app link
  std::atomic<bool> app_ready_{false};        // headset info received and stream configured
  FramePacer pacer_;
  std::atomic<int64_t> frame_period_ns_{11111111};
  std::atomic<bool> space_warp_{false};
  void SendSpaceWarp();
  int64_t last_app_stats_ms_ = 0;
  std::atomic<uint32_t> audio_seq_{0};

  // Tracking.
  mutable std::mutex track_mu_;
  mutable std::condition_variable track_cv_;
  TrackedPose head_, ctrl_[2];
  std::array<TrackedPose, nlp::kBodyJoints> body_{};   // under track_mu_
  HandJointPose hand_joints_[2][kTrackedHandJoints];   // under track_mu_
  int64_t hand_received_ns_[2] = {0, 0};               // PC clock of the last sample with that hand tracked
  bool hand_mode_logged_[2] = {false, false};
  HandJointPose finger_joints_[2][kTrackedHandJoints];   // under track_mu_, in the grip space
  int64_t fingers_received_ns_[2] = {0, 0};              // PC clock of the last sample, 0: none
  std::atomic<uint32_t> finger_range_{0};
  std::atomic<bool> hand_devices_{false};
  mutable std::mutex body_mu_;
  std::string body_trackers_;   // under body_mu_
  std::atomic<uint64_t> body_gen_{0};
  HandSmoother hand_smoother_[2];                      // under track_mu_
  std::atomic<int> hand_smoothing_pct_{30};
  std::atomic<int> controller_prediction_ms_{0};
  std::atomic<bool> separate_ring_{true};
  // Where the runtime puts a controller's aim pose relative to its grip pose, measured on the controllers themselves
  // (rotation x y z w, position in the grip's frame): a hand's ray becomes the controller pose that points the same way.
  float grip_to_aim_q_[2][4] = {{0, 0, 0, 1}, {0, 0, 0, 1}};
  float grip_to_aim_p_[2][3] = {};
  bool grip_to_aim_known_[2] = {false, false};
  TrackedPose aim_[2];                                 // under track_mu_, the aim pose as sent
  int64_t body_received_ns_ = 0;                       // PC clock, under track_mu_
  bool body_logged_ = false, face_logged_ = false;
  int face_packets_ = 0;            // sent to VRCFaceTracking since the last report
  int64_t face_report_ns_ = 0;
  float face_tongue_ = 0;           // furthest out since the last report
  float face_stretch_ = 0;          // mouth stretched the most meanwhile, with the tongue out
  float face_corners_ = 0;          // mouth corners furthest down meanwhile, with the tongue out
  uintptr_t face_socket_ = ~uintptr_t(0);              // UDP socket to VRCFaceTracking (INVALID_SOCKET: none yet)
  void SendFace(const uint8_t* d, size_t n);
  ControllerInput input_[2];
  nlp::Battery battery_{{-1, -1, -1}, {-1, -1, -1}};   // under track_mu_
  int64_t tracking_ms_ = 0;         // PC clock of the last Tracking message, under track_mu_
  Fov fov_[2];
  Fov render_fov_[2];
  bool render_fov_set_ = false;
  float ipd_ = 0.0655f;
  float match_sum_ = 0, match_max_ = 0;
  int match_n_ = 0;
  int64_t last_match_log_ms_ = 0;
  std::atomic<uint64_t> tracking_gen_{0};
  std::string headset_model_;   // under track_mu_
  std::atomic<bool> vive_{false};   // the headset is an HTC VIVE (its controllers' grip pose differs from PICO's)
  std::atomic<uint64_t> headset_gen_{0};
  std::array<TrackedPose, 128> history_{};  // head poses received, to match the render pose
  // Foveated encoder: the last valid gaze and when it came, and where each eye's disc is, 0..1 of the view (under track_mu_).
  nlp::Gaze gaze_{};
  int64_t gaze_ms_ = 0;
  float fovea_at_[2][2] = {{0.5f, 0.5f}, {0.5f, 0.5f}};
  std::atomic<bool> fovea_show_{false};
  // What is sent of the picture: as set now or, while resize_pending_, for the next frame (under gpu_mu_).
  struct Sizes {
    int encode, edge_pct;
    bool fovea;
    int zone, outside;
    bool operator==(const Sizes& o) const {
      return encode == o.encode && edge_pct == o.edge_pct && fovea == o.fovea && zone == o.zone && outside == o.outside;
    }
  };
  Sizes sizes_{};
  std::atomic<bool> resize_pending_{false};
  std::atomic<bool> headset_fovea_{false};   // from HeadsetInfo (kInfoFovea)
  nlp::Fovea fovea_;                         // the foveated encoder's picture, off without one; written while both encoders are idle
  nlp::EdgeWarp Warp() const { return fovea_.on() ? nlp::EdgeWarp{} : s_.Warp(); }
  int EncodeWidth() const { return fovea_.on() ? fovea_.width() : s_.EncodeSize(); }
  int EncodeHeight() const { return fovea_.on() ? fovea_.height() : s_.EncodeSize(); }
  void PlaceZones(uint8_t out[2][2]);   // the middle of each eye's sharp zone, in 1/255 of the view
  size_t history_pos_ = 0;

  // GPU and encoding.
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
  std::mutex gpu_mu_;
  // Where the left eye's encode time goes (the "video:" line): the GPU signals fence_ once the eye images are drawn,
  // which waits for the game's own picture, then once the left one is ready for the encoder. Null before Windows 10 1703.
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> fence_ctx_;
  Microsoft::WRL::ComPtr<ID3D11Fence> fence_;
  uint64_t fence_value_ = 0;   // last value signalled, under gpu_mu_
  uint64_t SignalGpu() { return fence_ && SUCCEEDED(fence_ctx_->Signal(fence_.Get(), fence_value_ + 1)) ? ++fence_value_ : 0; }
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> warp_vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> warp_ps_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> warp_cb_;
  struct CachedView {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    bool linear = false;
  };
  std::map<ID3D11Texture2D*, CachedView> srv_cache_;
  struct EyePipe {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> copy;  // composited eye image (RGBA)
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    // Edge compression, foveated encoder: copy (with mipmaps, so what is made smaller does not alias) drawn into
    // `warped`, which is what the encoder gets.
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> copy_srv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> warped;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> warped_rtv;
    // Sharpening with edge compression: copy sharpened at full size (with mipmaps, for the warp), then warped.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> sharp;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> sharp_rtv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sharp_srv;
    // Encoded below the rendered size without edge compression: copy scaled across into `across` (encoded width,
    // rendered height), then down into `scaled`, then sharpened into `scaled_sharp` (ScaleSharpen).
    Microsoft::WRL::ComPtr<ID3D11Texture2D> across, scaled, scaled_sharp;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> across_rtv, scaled_rtv, scaled_sharp_rtv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> across_srv, scaled_srv;
    Nv12Converter conv;
    std::unique_ptr<VideoEncoder> enc;
    bool ready = false;
    int src_w = 0, src_h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::thread worker;
    std::mutex mu;
    std::condition_variable cv;
    bool has_job = false;
    bool copy_free = true;   // the encoder has read the eye image: the next frame may be drawn into it
    bool encoding = false;   // a job taken, its encode and send not finished
    uint32_t frame = 0;
    uint64_t drawn = 0;   // fence_ value once this frame's eye images are drawn (0: not timed)
    TrackedPose pose;
    bool key = false;
    double encode_ms = 0;
    int enc_kbps = 0;   // bitrate the encoder was last given
    BitrateCalibration calib;   // how many times more the encoder makes than it is given (bitrate_calibration.h)
    float calib_logged = 1.0f;  // gain last logged
    uint8_t fovea_xy[2] = {128, 128};   // the middle of this frame's edge compression (nl_protocol.h, kVideoFovea)
  } eye_[2];
  bool InitWarp(std::string* err);
  void DrawWarp(EyePipe& p, float cx, float cy, bool round);   // centre zone at (cx, cy)
  Microsoft::WRL::ComPtr<ID3D11Buffer> fovea_cb_;   // the warp's centre zone, per draw
  // The foveated encoder's picture (fovea.h), the inset's left and top at `at` in the view.
  void DrawFovea(EyePipe& p, const int at[2]);
  Microsoft::WRL::ComPtr<ID3D11PixelShader> fovea_ps_;
  bool InitSharpen(std::string* err);
  // Sharpens src (w x h) into dst. Edge compression: the full-size picture, centre of the sharp zone at (cx, cy),
  // edges kept within their neighbours. Otherwise the picture as encoded, edges overshooting a little (overshoot).
  void DrawSharpen(ID3D11ShaderResourceView* src, ID3D11RenderTargetView* dst, int w, int h, float cx, float cy,
                   float overshoot, bool round = false);
  // Without edge compression, a picture encoded below the rendered size: Lanczos-3, across then down.
  bool InitScale(std::string* err);
  void ScaleSharpen(EyePipe& p);
  Microsoft::WRL::ComPtr<ID3D11PixelShader> scale_across_ps_, scale_down_ps_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> scale_cb_;
  void DrawPass(ID3D11PixelShader* ps, ID3D11Buffer* cb, ID3D11ShaderResourceView* src, ID3D11RenderTargetView* dst,
                int w, int h);
  int SharpenPct() const { return SharpenOf(s_.sharpen_pct, headset_sharpen_pct_); }
  bool PcSharpen() const { return SharpenPct() > 0; }
  std::atomic<bool> headset_round_{false};   // from HeadsetInfo (kInfoRoundWarp)
  std::atomic<int> headset_sharpen_pct_{0};   // from HeadsetInfo, or kSharpenAuto; 0 when the headset sharpens the video itself
  Microsoft::WRL::ComPtr<ID3D11PixelShader> sharpen_ps_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> sharpen_cb_;
  uint32_t frame_index_ = 0;
  std::atomic<bool> need_key_{true};
  AudioCapture audio_out_;
  std::atomic<bool> audio_on_{true};  // audio_device != "off", changed live
  static void WriteAudioSources(const std::vector<std::string>& names);
  // Once a second, the stream as the driver sees it, for the VR Performance Logger (VRPL repository, src/Streamers/NewLinkLive.cs):
  // %LOCALAPPDATA%\NewLink\driver-live.json. Counted since the previous write (live_, under live_mu_).
  void WriteDriverLive(double secs);
  struct LiveCounts {
    int presented = 0, encoded = 0;   // frames SteamVR presented while streaming, frames the left eye's encoder sent
    double enc_ms_sum = 0, enc_ms_max = 0;
    size_t bytes = 0;                 // left eye
  };
  std::mutex live_mu_;
  LiveCounts live_;
  // GPU and encoder in use, or why the video cannot be encoded (CheckEncoder, EnsureEyePipeline), under live_mu_.
  std::string gpu_name_, encoder_name_, encoder_error_;
  // Video pipeline that failed to build: the reason last logged, and when to try again (SubmitFrame's thread only).
  std::string pipeline_err_;
  int64_t pipeline_retry_ms_ = 0;
  std::atomic<int> live_waited_{0}, live_busy_skips_{0}, live_rate_skips_{0};
  AudioPlayback mic_;
  std::string mic_name_;     // device the microphone plays on (mic_device resolved at Start), empty: none
  std::atomic<int> headset_volume_{100}, mic_volume_{100};   // percent, changed live (ApplyLive)
  std::atomic<bool> mic_enabled_{true};
  // The headset app applies the volume and the microphone itself and shares them with its menu (kAudioSettings): the
  // PC then sends them instead of scaling its sound, and writes the menu's changes for the app (headset-audio.txt).
  std::atomic<bool> headset_audio_settings_{false};
  // Last change made in the headset menu (ms): the app's copy of it, coming back through the live file, is not sent.
  std::atomic<int64_t> menu_audio_ms_{0};
  static constexpr int64_t kMenuAudioQuietMs = 2000;
  void SendAudioSettings();
  static void WriteHeadsetAudio(int volume, bool mic);
  void PushMic(const int16_t* pcm, size_t frames);           // to mic_, at mic_volume_
  int64_t last_stats_ms_ = 0, last_snapshot_check_ms_ = 0;
  double enc_sum_ = 0;
  int enc_n_ = 0;
  double split_ms_[4] = {};   // left eye's encoder thread: hand over, picture drawn, own passes, encoder
  int split_n_ = 0;
  std::atomic<int> present_us_{0}, present_max_us_{0};   // time SubmitFrame held SteamVR's Present, frames taken only
  size_t bytes_ = 0;
  // SubmitFrame: longest wait for the previous encode inside SteamVR's Present, and frames left out after it.
  static constexpr int kEncoderWaitMs = 3;
  std::atomic<int> busy_skips_{0};
  std::atomic<int> queued_frames_{0};   // eyes posted while their encoder was still busy (waited, not left out)
  // Adaptive bitrate: sampled before each frame is written; rate_kbps_ is what the encoders get.
  void SampleRate();
  std::mutex rate_mu_;
  RateController rate_;
  uint64_t rate_written_ = 0;           // last sample's byte count: lower means a new connection
  std::atomic<uint32_t> rate_rtt_us_{0}, rate_min_rtt_us_{0};
  int64_t rate_log_ms_ = 0;
  bool rate_low_logged_ = false;
  std::atomic<int> rate_kbps_{0};
  FrameBudget budget_;   // what a slow game leaves of it goes to the pictures it makes
  std::atomic<bool> rate_skip_{false};
  std::atomic<int> rate_skips_{0};
  std::atomic<bool> bitrate_refused_{false};   // logged once
  std::atomic<bool> frame_sync_{true};
};

}  // namespace newlink
