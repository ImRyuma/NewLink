// mic_gain_test: plays a 1 kHz tone (RMS -23.0 dBFS) through AudioPlayback, as the headset microphone is played, and
// records the cable's recording side. The level that comes back should match whatever cable is used (gain ~0 dB),
// boost of the recording side (Steam Streaming Microphone: +30 dB) included.
//   mic_gain_test [--off] [output name part, default: the cable FindVirtualCable picks] [recording name part]
// --off turns the correction off: the level then shows the recording side's own boost.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "../src/audio.h"

using Microsoft::WRL::ComPtr;

static std::string Lower(std::string s) {
  for (auto& c : s) c = char(tolower((unsigned char)c));
  return s;
}

static ComPtr<IMMDevice> FindCapture(const std::string& part) {
  ComPtr<IMMDeviceEnumerator> en;
  ComPtr<IMMDeviceCollection> col;
  UINT n = 0;
  CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
  if (!en || FAILED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col))) return nullptr;
  col->GetCount(&n);
  for (UINT i = 0; i < n; i++) {
    ComPtr<IMMDevice> d;
    ComPtr<IPropertyStore> ps;
    PROPVARIANT v;
    PropVariantInit(&v);
    col->Item(i, &d);
    std::string name;
    if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) &&
        v.vt == VT_LPWSTR) {
      char b[512];
      WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, b, sizeof b, nullptr, nullptr);
      name = b;
    }
    PropVariantClear(&v);
    if (Lower(name).find(Lower(part)) != std::string::npos) {
      std::printf("recording: %s\n", name.c_str());
      return d;
    }
  }
  return nullptr;
}

// RMS of channel 0 over `seconds`, in dBFS.
static double RecordRms(IMMDevice* dev, double seconds) {
  ComPtr<IAudioClient> ac;
  WAVEFORMATEX* w = nullptr;
  ComPtr<IAudioCaptureClient> cc;
  if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac)) || FAILED(ac->GetMixFormat(&w)) ||
      FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10'000'000, 0, w, nullptr)) ||
      FAILED(ac->GetService(IID_PPV_ARGS(&cc))))
    return -999;
  bool flt = w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
             (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
              reinterpret_cast<WAVEFORMATEXTENSIBLE*>(w)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
  const size_t want = size_t(seconds * w->nSamplesPerSec);
  size_t got = 0;
  double sum = 0;
  ac->Start();
  while (got < want) {
    Sleep(10);
    UINT32 pk = 0;
    while (SUCCEEDED(cc->GetNextPacketSize(&pk)) && pk) {
      BYTE* data;
      UINT32 frames;
      DWORD flags;
      cc->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
      for (UINT32 i = 0; i < frames && got < want; i++, got++) {
        double s = 0;
        if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT))
          s = flt ? reinterpret_cast<float*>(data)[i * w->nChannels]
                  : reinterpret_cast<int16_t*>(data)[i * w->nChannels] / 32768.0;
        sum += s * s;
      }
      cc->ReleaseBuffer(frames);
    }
  }
  ac->Stop();
  CoTaskMemFree(w);
  return 20 * std::log10(std::sqrt(sum / double(want)) + 1e-12);
}

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  bool off = false;
  std::vector<std::string> args;
  for (int i = 1; i < argc; i++) {
    if (std::string(argv[i]) == "--off") off = true;
    else args.push_back(argv[i]);
  }
  const std::string out = args.size() > 0 ? args[0] : newlink::FindVirtualCable();
  if (out.empty()) { std::printf("no virtual cable found\n"); return 1; }
  std::printf("output: %s%s\n", out.c_str(), off ? " (boost correction off)" : "");
  // Recording side: the given name part, else the part of the output name in brackets ("Steam Streaming Microphone").
  const size_t a = out.find('('), b = out.find(')');
  ComPtr<IMMDevice> rec = FindCapture(args.size() > 1 ? args[1] : a != std::string::npos && b > a ? out.substr(a + 1, b - a - 1) : out);
  if (!rec) { std::printf("recording side not found\n"); return 1; }

  newlink::AudioPlayback play;
  play.SetBoostCompensation(!off);
  play.Start(out, [](const std::string& s) { std::printf("%s\n", s.c_str()); });
  std::atomic<bool> stop{false};
  std::thread feeder([&] {  // 10 ms blocks of 48 kHz stereo, as the headset sends them
    // Paced by the clock, not by Sleep(10), which lasts up to 16 ms and would starve the player.
    uint64_t t = 0;
    std::vector<int16_t> block(480 * 2);
    const ULONGLONG start = GetTickCount64();
    while (!stop) {
      while (t < (GetTickCount64() - start) * 48) {
        for (size_t i = 0; i < 480; i++, t++)
          block[i * 2] = block[i * 2 + 1] = int16_t(0.1 * 32767 * std::sin(2 * 3.14159265358979 * 1000.0 * double(t) / 48000));
        play.Push(block.data(), 480);
      }
      Sleep(2);
    }
  });
  Sleep(1000);
  const double rms = RecordRms(rec.Get(), 2.0);
  stop = true;
  feeder.join();
  play.Stop();
  std::printf("sent RMS -23.0 dBFS, got %+.1f dBFS: gain %+.1f dB\n", rms, rms + 23.01);
  return std::fabs(rms + 23.01) < 1.5 ? 0 : 2;
}
