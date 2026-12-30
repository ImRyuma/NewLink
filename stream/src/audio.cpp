#include "audio.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace newlink {
namespace {

std::string Utf8(const wchar_t* w) {
  char b[512] = {};   // a name too long to fit is cut, never read past the end
  WideCharToMultiByte(CP_UTF8, 0, w, -1, b, sizeof b - 1, nullptr, nullptr);
  return b;
}

std::string Lower(std::string s) {
  for (auto& c : s) c = char(std::tolower(uint8_t(c)));
  return s;
}

std::string Name(IMMDevice* d, const PROPERTYKEY& key = PKEY_Device_FriendlyName) {
  ComPtr<IPropertyStore> ps;
  PROPVARIANT v;
  PropVariantInit(&v);
  std::string n;
  if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(key, &v)) && v.vt == VT_LPWSTR)
    n = Utf8(v.pwszVal);
  PropVariantClear(&v);
  return n;
}

// Render device whose name contains `match` (case-insensitive); the default output if match is empty.
ComPtr<IMMDevice> FindRender(const std::string& match, std::string* name) {
  ComPtr<IMMDeviceEnumerator> en;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return nullptr;
  ComPtr<IMMDevice> dev;
  if (match.empty()) {
    en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
  } else {
    ComPtr<IMMDeviceCollection> col;
    UINT n = 0;
    if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) col->GetCount(&n);
    for (UINT i = 0; i < n && !dev; i++) {
      ComPtr<IMMDevice> d;
      col->Item(i, &d);
      if (d && Lower(Name(d.Get())).find(Lower(match)) != std::string::npos) dev = d;
    }
  }
  if (dev && name) *name = Name(dev.Get());
  return dev;
}

bool IsFloat(const WAVEFORMATEX* f) {
  if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
  if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
    auto* x = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
    return x->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
  }
  return false;
}

float SampleAt(const BYTE* data, const WAVEFORMATEX* f, size_t frame, int ch) {
  int c = ch < f->nChannels ? ch : f->nChannels - 1;
  size_t i = frame * f->nChannels + size_t(c);
  if (IsFloat(f)) return reinterpret_cast<const float*>(data)[i];
  if (f->wBitsPerSample == 16) return reinterpret_cast<const int16_t*>(data)[i] / 32768.0f;
  if (f->wBitsPerSample == 32) return reinterpret_cast<const int32_t*>(data)[i] / 2147483648.0f;
  return 0.0f;
}

int16_t ToS16(float v) { return int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); }

// Volume control of the recording side of the cable `render` plays into: the recording device of the same audio
// device (same interface name, "Steam Streaming Microphone", "VB-Audio Virtual Cable"...), the one with the same
// full name first ("Line 1 (Virtual Audio Cable)" on both sides). Null when there is none or it is ambiguous.
// Cables whose recording side really applies its Windows level to what is played into them (measured with
// stream/tools/mic_gain_test). Virtual Audio Cable does not: its level changes nothing.
bool AppliesRecordingLevel(const std::string& render_name) {
  return Lower(render_name).find("steam streaming microphone") != std::string::npos;
}

ComPtr<IAudioEndpointVolume> RecordingSideVolume(IMMDevice* render) {
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IMMDeviceCollection> col;
  UINT n = 0;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
      FAILED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) || FAILED(col->GetCount(&n)))
    return nullptr;
  const std::string name = Name(render), iface = Name(render, PKEY_DeviceInterface_FriendlyName);
  if (iface.empty()) return nullptr;
  ComPtr<IMMDevice> same_name, same_iface;
  int iface_matches = 0;
  for (UINT i = 0; i < n; i++) {
    ComPtr<IMMDevice> d;
    if (FAILED(col->Item(i, &d)) || Name(d.Get(), PKEY_DeviceInterface_FriendlyName) != iface) continue;
    iface_matches++;
    same_iface = d;
    if (Name(d.Get()) == name) same_name = d;
  }
  ComPtr<IMMDevice> pick = same_name ? same_name : iface_matches == 1 ? same_iface : nullptr;
  ComPtr<IAudioEndpointVolume> vol;
  if (pick) pick->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &vol);
  return vol;
}

}  // namespace

namespace {
std::vector<std::string> SplitSources(const std::string& s) {
  std::vector<std::string> out;
  size_t from = 0;
  while (from <= s.size()) {
    size_t bar = s.find('|', from);
    if (bar == std::string::npos) bar = s.size();
    if (bar > from) out.push_back(Lower(s.substr(from, bar - from)));
    from = bar + 1;
  }
  return out;
}
}  // namespace

std::vector<std::string> ListRenderDevices() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  std::vector<std::string> out;
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IMMDeviceCollection> col;
  UINT n = 0;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
      SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)))
    col->GetCount(&n);
  for (UINT i = 0; i < n; i++) {
    ComPtr<IMMDevice> d;
    col->Item(i, &d);
    if (d) out.push_back(Name(d.Get()));
  }
  return out;
}

std::string ChooseMicDevice(const std::vector<std::string>& devices, const std::string& option, const std::string& source) {
  if (option == "off") return "";
  const std::vector<std::string> sent = source == "off" ? std::vector<std::string>{} : SplitSources(source);
  auto free = [&](const std::string& name) {
    return std::none_of(sent.begin(), sent.end(), [&](const std::string& p) { return Lower(name).find(p) != std::string::npos; });
  };
  if (!option.empty()) return free(option) ? option : "";
  // Voicemeeter's spare virtual input (Banana: AUX, Potato: VAIO3; never its main input, often Windows' default output,
  // which carries the PC sound), then Steam's microphone, then the plain cables.
  for (const char* key : {"voicemeeter aux vaio", "voicemeeter vaio3", "steam streaming microphone",
                          "vb-audio virtual cable", "virtual audio cable"})
    for (const std::string& d : devices)
      if (Lower(d).find(key) != std::string::npos && free(d)) return d;
  return "";
}

std::string MicDevice(const std::string& option, const std::string& source) {
  return ChooseMicDevice(option.empty() ? ListRenderDevices() : std::vector<std::string>{}, option, source);
}

// ---- Stereo conversion and drift buffer ----

void StereoResampler::Configure(uint32_t rate, int channels, uint32_t mask) {
  step_ = double(rate ? rate : 48000) / 48000.0;
  channels_ = channels > 0 ? channels : 2;
  gain_l_.assign(size_t(channels_), 0.0f);
  gain_r_.assign(size_t(channels_), 0.0f);
  if (channels_ == 1) { gain_l_[0] = gain_r_[0] = 1.0f; Reset(); return; }
  if (mask == 0)  // no layout given: the usual one for that many channels
    mask = channels_ == 4 ? 0x33u : channels_ == 6 ? 0x3Fu : channels_ == 8 ? 0x63Fu : 0x3u;
  const float h = 0.7071f;
  // Speaker bits in channel order (ksmedia.h SPEAKER_*): FL FR FC LFE BL BR FLC FRC BC SL SR TC, then the top ones.
  const float kL[] = {1, 0, h, 0, h, 0, 1, 0, 0.5f, h, 0, 0, h, 0.5f, 0, h, 0.5f, 0};
  const float kR[] = {0, 1, h, 0, 0, h, 0, 1, 0.5f, 0, h, 0, 0, 0.5f, h, 0, 0.5f, h};
  int ch = 0;
  for (int bit = 0; bit < 18 && ch < channels_; bit++)
    if (mask & (1u << bit)) { gain_l_[size_t(ch)] = kL[bit]; gain_r_[size_t(ch)] = kR[bit]; ch++; }
  if (ch == 0) { gain_l_[0] = 1; gain_r_[1] = 1; }
  Reset();
}

void StereoResampler::Process(const float* in, size_t frames, std::vector<float>* out) {
  if (frames == 0) return;
  auto frame = [&](long i, float* l, float* r) {
    if (i < 0) { *l = last_l_; *r = last_r_; return; }
    const float* f = in + size_t(i) * size_t(channels_);
    float a = 0, b = 0;
    for (int c = 0; c < channels_; c++) { a += f[c] * gain_l_[size_t(c)]; b += f[c] * gain_r_[size_t(c)]; }
    *l = a;
    *r = b;
  };
  const double end = double(frames) - 1.0;
  for (; pos_ < end; pos_ += step_) {
    const long i = long(std::floor(pos_));
    const float t = float(pos_ - double(i));
    float l0, r0, l1, r1;
    frame(i, &l0, &r0);
    frame(i + 1, &l1, &r1);
    out->push_back(l0 + (l1 - l0) * t);
    out->push_back(r0 + (r1 - r0) * t);
  }
  frame(long(frames) - 1, &last_l_, &last_r_);
  pos_ -= double(frames);
}

void DriftBuffer::Push(const float* stereo, size_t frames) {
  std::lock_guard<std::mutex> l(mu_);
  q_.insert(q_.end(), stereo, stereo + frames * 2);
  const size_t kMax = 4800 * 2;  // 100 ms: the reader stopped or fell far behind, keep the newest 20 ms
  if (q_.size() > kMax) q_.erase(q_.begin(), q_.end() - 960 * 2);
}

size_t DriftBuffer::level() {
  std::lock_guard<std::mutex> l(mu_);
  return q_.size() / 2;
}

bool DriftBuffer::MixInto(float* mix, size_t frames) {
  std::lock_guard<std::mutex> l(mu_);
  const size_t have = q_.size() / 2, target = 2 * frames;  // 20 ms for 10 ms blocks
  if (!primed_) {
    if (have < target) return false;
    primed_ = true;
  }
  if (have < frames) {  // ran dry (the output went quiet or stalled): silent until 20 ms are queued again
    primed_ = false;
    return false;
  }
  if (have > 5 * frames) q_.erase(q_.begin(), q_.end() - long(target * 2));  // a burst after a stall
  const size_t now = q_.size() / 2;
  size_t take = frames;
  if (now > target + frames / 2) take = frames + 1;
  else if (now < target - frames / 2) take = frames - 1;
  for (size_t k = 0; k < frames; k++) {
    const double p = frames > 1 ? double(k) * double(take - 1) / double(frames - 1) : 0.0;
    const size_t i = size_t(p);
    const size_t j = std::min(i + 1, take - 1);
    const float t = float(p - double(i));
    mix[k * 2] += q_[i * 2] + (q_[j * 2] - q_[i * 2]) * t;
    mix[k * 2 + 1] += q_[i * 2 + 1] + (q_[j * 2 + 1] - q_[i * 2 + 1]) * t;
  }
  q_.erase(q_.begin(), q_.begin() + long(take * 2));
  return true;
}

// ---- Capture ----

namespace {

constexpr uint32_t kBlock = 480;  // 10 ms at 48 kHz

float ReadSample(const BYTE* data, const WAVEFORMATEX* f, size_t i) {
  if (IsFloat(f)) return reinterpret_cast<const float*>(data)[i];
  const int bytes = f->nBlockAlign / (f->nChannels ? f->nChannels : 1);
  if (bytes == 2) return reinterpret_cast<const int16_t*>(data)[i] / 32768.0f;
  if (bytes == 4) return float(reinterpret_cast<const int32_t*>(data)[i] / 2147483648.0);
  if (bytes == 3) {
    const BYTE* p = data + i * 3;
    const int32_t v = int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24);
    return float(v / 2147483648.0);
  }
  return 0.0f;
}

std::string DeviceId(IMMDevice* d) {
  LPWSTR id = nullptr;
  std::string s;
  if (SUCCEEDED(d->GetId(&id)) && id) s = Utf8(id);
  CoTaskMemFree(id);
  return s;
}

// The bus the device is on (PKEY_Device_EnumeratorName): USB, HDAUDIO, BTHENUM... for hardware, ROOT or SWD for
// software devices (virtual cables, mixers' inputs, streaming apps' speakers).
bool IsVirtual(IMMDevice* d) {
  const PROPERTYKEY kEnumerator = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 24};
  ComPtr<IPropertyStore> ps;
  PROPVARIANT v;
  PropVariantInit(&v);
  std::string e;
  if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(kEnumerator, &v)) && v.vt == VT_LPWSTR)
    e = Lower(Utf8(v.pwszVal));
  PropVariantClear(&v);
  return e.empty() || e == "root" || e == "swd";
}

// A streaming app's virtual speakers (Virtual Desktop, Steam Link, ALVR, VIVE Business Streaming...): their sound goes
// to a headset that is not streaming, nowhere else, so it is never heard twice. SteamVR or the app itself often makes
// them the default output while the user streams with NewLink.
bool IsStreamingSpeakers(const std::string& name) {
  const std::string n = Lower(name);
  for (const char* key : {"virtual desktop", "steam streaming speakers", "alvr", "vive virtual audio", "oculus virtual audio",
                          "meta virtual audio", "pico virtual audio", "streaming assistant"})
    if (n.find(key) != std::string::npos) return true;
  return false;
}

// Whether another program has an active audio stream on the device (this process's own streams left out: the
// headset microphone it plays, SteamVR's own sound).
bool SomethingPlays(IMMDevice* d) {
  ComPtr<IAudioSessionManager2> mgr;
  ComPtr<IAudioSessionEnumerator> se;
  int n = 0;
  if (FAILED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &mgr)) ||
      FAILED(mgr->GetSessionEnumerator(&se)) || FAILED(se->GetCount(&n)))
    return false;
  const DWORD self = GetCurrentProcessId();
  for (int i = 0; i < n; i++) {
    ComPtr<IAudioSessionControl> c;
    ComPtr<IAudioSessionControl2> c2;
    AudioSessionState st = AudioSessionStateInactive;
    DWORD pid = 0;
    if (FAILED(se->GetSession(i, &c)) || FAILED(c->GetState(&st)) || st != AudioSessionStateActive) continue;
    if (SUCCEEDED(c.As(&c2)) && SUCCEEDED(c2->GetProcessId(&pid)) && pid == self) continue;
    return true;
  }
  return false;
}

}  // namespace

int MatchOutput(const std::vector<AudioOutput>& all, const std::string& match) {
  if (match.empty()) return -1;
  for (size_t i = 0; i < all.size(); i++)
    if (Lower(all[i].name).find(Lower(match)) != std::string::npos) return int(i);
  return -1;
}

std::vector<size_t> ChooseOutputs(const std::vector<AudioOutput>& all, const std::string& source, const std::string& mic) {
  std::vector<size_t> want;
  const int mic_at = MatchOutput(all, mic);
  auto add = [&](size_t i) {
    if (int(i) != mic_at && std::find(want.begin(), want.end(), i) == want.end()) want.push_back(i);
  };
  if (source == "off") return want;
  if (source.empty()) {
    for (size_t i = 0; i < all.size(); i++) if (all[i].playing) add(i);
    if (want.empty()) for (size_t i = 0; i < all.size(); i++) if (all[i].is_default) add(i);
    return want;
  }
  for (const std::string& p : SplitSources(source)) {  // a full name, else the first output whose name contains it
    int hit = -1;
    for (size_t i = 0; i < all.size() && hit < 0; i++) if (Lower(all[i].name) == p) hit = int(i);
    if (hit < 0) hit = MatchOutput(all, p);
    if (hit >= 0) add(size_t(hit));
  }
  return want;
}

namespace {

// Device-change notifications (outputs plugged, removed, default changed): the capture chooses again at once.
class Notifier : public IMMNotificationClient {
 public:
  explicit Notifier(AudioCapture* capture) : capture_(capture) {}
  ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(++refs_); }
  ULONG STDMETHODCALLTYPE Release() override { return ULONG(--refs_); }  // lives on AudioCapture::Pick's stack
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) {
      *out = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { capture_->ChooseAgain(); return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { capture_->ChooseAgain(); return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { capture_->ChooseAgain(); return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
    if (flow == eRender && role == eConsole) capture_->ChooseAgain();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

 private:
  AudioCapture* capture_;
  std::atomic<long> refs_{1};
};

int64_t NowMs() { return int64_t(GetTickCount64()); }

}  // namespace

// One output being captured: its own thread reads the loopback packets into `buffer`; reopened if it fails.
struct AudioCapture::Device {
  std::string id, name;
  DriftBuffer buffer;
  std::atomic<bool> running{true};
  std::thread th;
  int64_t wanted_ms = 0;  // last time the choice still wanted it
  std::function<void(const std::string&)> log;

  void Run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool reported = false;
    StereoResampler rs;
    std::vector<float> in, out;
    const int wn = MultiByteToWideChar(CP_UTF8, 0, id.c_str(), -1, nullptr, 0);
    std::wstring wid(size_t(wn > 0 ? wn : 1), L'\0');
    if (wn > 0) MultiByteToWideChar(CP_UTF8, 0, id.c_str(), -1, wid.data(), wn);
    while (running) {
      ComPtr<IMMDeviceEnumerator> en;
      ComPtr<IMMDevice> dev;
      ComPtr<IAudioClient> ac;
      WAVEFORMATEX* fmt = nullptr;
      ComPtr<IAudioCaptureClient> cap;
      if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
          FAILED(en->GetDevice(wid.c_str(), &dev)) ||
          FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac)) || FAILED(ac->GetMixFormat(&fmt)) ||
          FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2'000'000, 0, fmt, nullptr)) ||
          FAILED(ac->GetService(IID_PPV_ARGS(&cap))) || FAILED(ac->Start())) {
        if (log && !reported) log("audio: cannot capture \"" + name + "\", retrying");
        reported = true;
        if (fmt) CoTaskMemFree(fmt);
        for (int i = 0; i < 20 && running; i++) Sleep(100);
        continue;
      }
      reported = false;
      uint32_t mask = 0;
      if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE) mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(fmt)->dwChannelMask;
      rs.Configure(fmt->nSamplesPerSec, fmt->nChannels, mask);
      if (log)
        log("audio: capturing \"" + name + "\" (" + std::to_string(fmt->nSamplesPerSec) + " Hz, " +
            std::to_string(fmt->nChannels) + " channels)");
      bool lost = false;
      while (running) {
        UINT32 n = 0;
        if (FAILED(cap->GetNextPacketSize(&n))) { lost = true; break; }
        if (n == 0) { Sleep(2); continue; }
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) { lost = true; break; }
        const size_t count = size_t(frames) * fmt->nChannels;
        in.resize(count);
        const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        for (size_t i = 0; i < count; i++) in[i] = silent ? 0.0f : ReadSample(data, fmt, i);
        cap->ReleaseBuffer(frames);
        out.clear();
        rs.Process(in.data(), frames, &out);
        buffer.Push(out.data(), out.size() / 2);
      }
      ac->Stop();
      CoTaskMemFree(fmt);
      if (lost && log) log("audio: lost \"" + name + "\", reopening");
      if (lost) for (int i = 0; i < 5 && running; i++) Sleep(100);
    }
    CoUninitialize();
  }
};

AudioCapture::AudioCapture() = default;
AudioCapture::~AudioCapture() { Stop(); }

bool AudioCapture::Start(const std::string& source, BlockFn fn, std::function<void(const std::string&)> log,
                         SourcesFn on_sources) {
  {
    std::lock_guard<std::mutex> l(source_mu_);
    source_ = source;
  }
  fn_ = std::move(fn);
  log_ = std::move(log);
  on_sources_ = std::move(on_sources);
  running_ = true;
  th_ = std::thread([this] { Run(); });
  return true;
}

void AudioCapture::ChooseAgain() {
  std::lock_guard<std::mutex> l(source_mu_);
  changed_ = true;
  wake_.notify_one();
}

void AudioCapture::SetSource(const std::string& source) {
  std::lock_guard<std::mutex> l(source_mu_);
  if (source == source_) return;
  source_ = source;
  changed_ = true;
  wake_.notify_one();
}

void AudioCapture::SetMicDevice(const std::string& match) {
  std::lock_guard<std::mutex> l(source_mu_);
  if (match == mic_) return;
  mic_ = match;
  changed_ = true;
  wake_.notify_one();
}

void AudioCapture::Stop() {
  {
    std::lock_guard<std::mutex> l(source_mu_);
    running_ = false;
    wake_.notify_one();
  }
  if (th_.joinable()) th_.join();
}

// Picks the outputs to capture and opens or closes their captures. In automatic mode an output that stops playing is
// kept 10 s (a pause between two sounds, a program reopening its stream).
void AudioCapture::Choose(void* enumerator, const std::string& source, const std::string& mic, bool force) {
  auto* en = static_cast<IMMDeviceEnumerator*>(enumerator);
  std::vector<AudioOutput> all;
  ComPtr<IMMDeviceCollection> col;
  UINT n = 0;
  if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) col->GetCount(&n);
  ComPtr<IMMDevice> def;
  if (source != "off") en->GetDefaultAudioEndpoint(eRender, eConsole, &def);
  const std::string def_id = def ? DeviceId(def.Get()) : "";
  for (UINT i = 0; i < n; i++) {
    ComPtr<IMMDevice> d;
    if (FAILED(col->Item(i, &d)) || !d) continue;
    AudioOutput o{DeviceId(d.Get()), Name(d.Get())};
    // Hardware outputs, and a streaming app's speakers, that a program plays on. Other virtual outputs (cables,
    // mixers' inputs) end up on a hardware one, captured there.
    o.playing = source != "off" && (!IsVirtual(d.Get()) || IsStreamingSpeakers(o.name)) && SomethingPlays(d.Get());
    o.is_default = !def_id.empty() && o.id == def_id;
    all.push_back(o);
  }
  const std::vector<size_t> want = ChooseOutputs(all, source, mic);
  const int mic_at = MatchOutput(all, mic);
  const std::string mic_id = mic_at < 0 ? "" : all[size_t(mic_at)].id;
  const int64_t now = NowMs();
  for (const size_t i : want) {
    const AudioOutput& w = all[i];
    auto it = std::find_if(devices_.begin(), devices_.end(), [&](const std::unique_ptr<Device>& d) { return d->id == w.id; });
    if (it != devices_.end()) { (*it)->wanted_ms = now; continue; }
    auto d = std::make_unique<Device>();
    d->id = w.id;
    d->name = w.name;
    d->wanted_ms = now;
    d->log = log_;
    Device* raw = d.get();
    d->th = std::thread([raw] { raw->Run(); });
    std::lock_guard<std::mutex> l(devices_mu_);
    devices_.push_back(std::move(d));
  }
  for (auto it = devices_.begin(); it != devices_.end();) {
    const bool present = std::any_of(all.begin(), all.end(), [&](const AudioOutput& o) { return o.id == (*it)->id; }) &&
                         (*it)->id != mic_id;
    const bool keep = present && (*it)->wanted_ms == now ? true
                    : present && source.empty() && !force && now - (*it)->wanted_ms < 10'000;
    if (keep) { ++it; continue; }
    std::unique_ptr<Device> gone;
    {
      std::lock_guard<std::mutex> l(devices_mu_);
      gone = std::move(*it);
      it = devices_.erase(it);
    }
    gone->running = false;
    if (gone->th.joinable()) gone->th.join();
  }
  std::vector<std::string> names;
  std::string joined;
  for (const auto& d : devices_) {
    names.push_back(d->name);
    joined += (joined.empty() ? "" : " + ") + d->name;
  }
  // The microphone's output is what this source would have sent: said once, the headset may be silent because of it.
  const std::vector<size_t> unfiltered = ChooseOutputs(all, source, "");
  const bool skipped = mic_at >= 0 && std::find(unfiltered.begin(), unfiltered.end(), size_t(mic_at)) != unfiltered.end();
  if (force) mic_skipped_ = false;
  if (skipped && !mic_skipped_ && log_)
    log_("audio: \"" + all[size_t(mic_at)].name + "\" is not sent to the headset: the headset microphone plays on it" +
         (want.empty() ? ". Choose the speakers or headphones as Windows' default output, or another sound source" : ""));
  mic_skipped_ = mic_skipped_ || skipped;
  if (joined != chosen_) {
    chosen_ = joined;
    if (log_)
      log_("audio: sending " + (joined.empty() ? std::string("nothing") : "\"" + joined + "\"") + " to the headset" +
           (source.empty() ? " (automatic)" : ""));
    if (on_sources_) on_sources_(names);
  }
}

// Chooses the outputs, in a thread of its own: listing them and asking what plays keeps Windows busy for milliseconds, and
// the sound goes out every 10.
void AudioCapture::Pick() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ComPtr<IMMDeviceEnumerator> en;
  CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
  Notifier notifier(this);
  if (en) en->RegisterEndpointNotificationCallback(&notifier);
  bool first = true;
  std::string last_source;
  while (running_) {
    std::string source, mic;
    {
      std::lock_guard<std::mutex> l(source_mu_);
      source = source_;
      mic = mic_;
      changed_ = false;
    }
    if (en) Choose(en.Get(), source, mic, !first && source != last_source);
    last_source = source;
    first = false;
    // Automatic: a program may start to play at any time. Picked by hand: Windows tells when the outputs change.
    std::unique_lock<std::mutex> l(source_mu_);
    wake_.wait_for(l, std::chrono::seconds(source.empty() ? 1 : 10), [&] { return changed_ || !running_; });
  }
  if (en) en->UnregisterEndpointNotificationCallback(&notifier);
  en.Reset();
  CoUninitialize();
}

void AudioCapture::Run() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  std::thread pick([this] { Pick(); });
  // The 10 ms clock: a high-resolution waitable timer where Windows has one (Windows 10 1803 and later).
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                        TIMER_ALL_ACCESS);
  if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
  LARGE_INTEGER freq, t0;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&t0);
  int64_t blocks = 0;
  std::vector<float> mix(kBlock * 2);
  std::vector<int16_t> pcm(kBlock * 2);
  while (running_) {
    std::fill(mix.begin(), mix.end(), 0.0f);
    {
      std::lock_guard<std::mutex> l(devices_mu_);
      for (auto& d : devices_) d->buffer.MixInto(mix.data(), kBlock);
    }
    for (size_t i = 0; i < mix.size(); i++) pcm[i] = ToS16(mix[i]);
    fn_(pcm.data(), kBlock);
    blocks++;
    // Wait for the next 10 ms mark; after a long stall (machine asleep, debugger) the clock starts again from now.
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    int64_t due = t0.QuadPart + blocks * freq.QuadPart / 100;
    if (now.QuadPart - due > freq.QuadPart / 10) { t0 = now; blocks = 0; due = now.QuadPart; }
    const int64_t wait_100ns = (due - now.QuadPart) * 10'000'000 / freq.QuadPart;
    if (wait_100ns > 0) {
      LARGE_INTEGER rel;
      rel.QuadPart = -wait_100ns;
      if (timer && SetWaitableTimer(timer, &rel, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 50);
      else Sleep(DWORD(wait_100ns / 10'000));
    }
  }
  pick.join();
  for (auto& d : devices_) { d->running = false; if (d->th.joinable()) d->th.join(); }
  devices_.clear();
  chosen_.clear();
  if (timer) CloseHandle(timer);
  CoUninitialize();
}

bool AudioPlayback::Start(const std::string& match, std::function<void(const std::string&)> log) {
  Stop();   // started again for another device (the microphone output, changed while SteamVR runs)
  match_ = match;
  log_ = std::move(log);
  running_ = true;
  th_ = std::thread([this] { Run(); });
  return true;
}

void AudioPlayback::Stop() {
  running_ = false;
  if (th_.joinable()) th_.join();
}

void AudioPlayback::Push(const int16_t* pcm, size_t frames) {
  std::lock_guard<std::mutex> l(mu_);
  queue_.insert(queue_.end(), pcm, pcm + frames * 2);
  const size_t kMax = 48000 / 10 * 2;  // keep at most 100 ms
  if (queue_.size() > kMax) queue_.erase(queue_.begin(), queue_.begin() + long(queue_.size() - kMax / 2));
}

void AudioPlayback::Run() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  // Reopened until it works and whenever the device goes away, as for the capture.
  bool reported = false;
  while (running_ && !match_.empty()) {
    std::string name;
    ComPtr<IMMDevice> dev = FindRender(match_, &name);
    ComPtr<IAudioClient> ac;
    WAVEFORMATEX* fmt = nullptr;
    ComPtr<IAudioRenderClient> rc;
    UINT32 buf_frames = 0;
    if (!dev || FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac)) ||
        FAILED(ac->GetMixFormat(&fmt)) || FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 400'000, 0, fmt, nullptr)) ||
        FAILED(ac->GetBufferSize(&buf_frames)) || FAILED(ac->GetService(IID_PPV_ARGS(&rc))) || FAILED(ac->Start())) {
      if (log_ && !reported) log_("audio: microphone output device \"" + match_ + "\" not available, retrying");
      reported = true;
      if (fmt) CoTaskMemFree(fmt);
      for (int i = 0; i < 20 && running_; i++) Sleep(100);
      continue;
    }
    reported = false;
    if (log_) log_("audio: headset microphone played on \"" + name + "\"");
    // Some recording sides boost what is played into them: Steam Streaming Microphone records at +30 dB by default
    // (its level at 100 % in Windows). Lowered by that much here, so that the microphone volume keeps its meaning.
    // Only on cables measured to apply that level: Virtual Audio Cable shows a level it does not apply, and a sound
    // card's speakers and its own microphone are unrelated.
    ComPtr<IAudioEndpointVolume> rec = AppliesRecordingLevel(name) ? RecordingSideVolume(dev.Get()) : nullptr;
    float gain = 1.0f, boost_db = 0.0f;
    int tick = 0;
    const double step = 48000.0 / double(fmt->nSamplesPerSec);
    double pos = 0;
    bool flt = IsFloat(fmt);
    bool lost = false;
    while (running_) {
      if (rec && tick++ % 100 == 0) {  // every 0.5 s: the user may change the level in Windows
        float level = 0.0f;
        if (SUCCEEDED(rec->GetMasterVolumeLevel(&level))) {
          // A level the user lowered stays theirs; the correction can be turned off in NewLink.
          const float db = compensate_ ? std::max(level, 0.0f) : 0.0f;
          if (std::fabs(db - boost_db) > 0.05f || tick == 1) {
            if (log_ && (db > 0.0f || boost_db > 0.0f || level > 0.0f)) {
              char b[200];
              if (db > 0.0f)
                std::snprintf(b, sizeof b, "audio: recording side of \"%s\" boosts %+.1f dB, microphone lowered to match",
                              name.c_str(), db);
              else
                std::snprintf(b, sizeof b, "audio: recording side of \"%s\" boosts %+.1f dB, correction off",
                              name.c_str(), level);
              log_(b);
            }
            boost_db = db;
            gain = float(std::pow(10.0, -db / 20.0));
          }
        }
      }
      Sleep(5);
      UINT32 pad = 0;
      if (FAILED(ac->GetCurrentPadding(&pad))) { lost = true; break; }
      UINT32 room = buf_frames - pad;
      std::lock_guard<std::mutex> l(mu_);
      size_t have = queue_.size() / 2;
      UINT32 n = UINT32(std::min<double>(room, have / step));
      if (n == 0) continue;
      BYTE* out = nullptr;
      if (FAILED(rc->GetBuffer(n, &out))) { lost = true; break; }
      for (UINT32 i = 0; i < n; i++, pos += step) {
        size_t s = std::min(size_t(pos), have - 1);
        for (int c = 0; c < fmt->nChannels; c++) {
          float v = queue_[s * 2 + (c & 1)] / 32768.0f * gain;
          if (flt) reinterpret_cast<float*>(out)[i * fmt->nChannels + c] = v;
          else if (fmt->wBitsPerSample == 16) reinterpret_cast<int16_t*>(out)[i * fmt->nChannels + c] = ToS16(v);
        }
      }
      rc->ReleaseBuffer(n, 0);
      size_t used = std::min(size_t(pos), have);
      queue_.erase(queue_.begin(), queue_.begin() + long(used * 2));
      pos -= double(used);
    }
    ac->Stop();
    CoTaskMemFree(fmt);
    if (lost && log_) log_("audio: lost \"" + name + "\", reopening");
    if (lost) for (int i = 0; i < 5 && running_; i++) Sleep(100);
  }
  CoUninitialize();
}

}  // namespace newlink
