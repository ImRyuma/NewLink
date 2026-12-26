// audio_dsp_test: checks the capture's sound conversion without any audio device (StereoResampler, DriftBuffer).
#include <cmath>
#include <cstdio>
#include <vector>

#include "../desktop/cable_switch.h"
#include "../src/audio.h"

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

int main() {
  const double kPi = 3.14159265358979;
  {  // 44.1 kHz stereo sine at 1 kHz, sent in uneven packets: 48000 frames out per second, same tone, same level.
    newlink::StereoResampler rs;
    rs.Configure(44100, 2, 0);
    std::vector<float> in(44100 * 2), out;
    for (int i = 0; i < 44100; i++) in[size_t(i) * 2] = in[size_t(i) * 2 + 1] = float(0.5 * std::sin(2 * kPi * 1000 * i / 44100.0));
    for (size_t at = 0, n = 441; at < 44100; at += n, n = n == 441 ? 97 : 441)
      rs.Process(in.data() + at * 2, std::min<size_t>(n, 44100 - at), &out);
    const size_t frames = out.size() / 2;
    Check(frames >= 47995 && frames <= 48001, "44.1 kHz -> 48 kHz: frame count");
    double err = 0, peak = 0;
    for (size_t i = 100; i < frames - 100; i++) {
      const double want = 0.5 * std::sin(2 * kPi * 1000 * double(i) / 48000.0);
      err = std::max(err, std::fabs(out[i * 2] - want));
      peak = std::max(peak, double(std::fabs(out[i * 2])));
    }
    std::printf("      max error %.4f, peak %.3f\n", err, peak);
    Check(err < 0.01, "44.1 kHz -> 48 kHz: no break between packets");
    Check(peak > 0.49 && peak < 0.51, "44.1 kHz -> 48 kHz: level kept");
  }
  {  // 5.1 (FL FR FC LFE BL BR): centre in both ears at -3 dB, LFE dropped, rears on their side.
    newlink::StereoResampler rs;
    rs.Configure(48000, 6, 0x3F);
    const float f[3 * 6] = {0, 0, 1, 0, 0, 0,   0, 0, 0, 1, 0, 0,   0, 0, 0, 0, 1, 0};
    std::vector<float> out;
    rs.Process(f, 3, &out);  // a 48 kHz packet of n frames gives n - 1 now, the last one with the next packet
    Check(out.size() == 4, "5.1: frames out");
    Check(std::fabs(out[0] - 0.7071f) < 1e-3 && std::fabs(out[1] - 0.7071f) < 1e-3, "5.1: centre in both ears");
    Check(out[2] == 0 && out[3] == 0, "5.1: LFE left out");
    out.clear();
    rs.Process(f, 1, &out);
    Check(out.size() == 2 && std::fabs(out[0] - 0.7071f) < 1e-3 && out[1] == 0, "5.1: rear left on the left");
  }
  {  // Mono in both ears.
    newlink::StereoResampler rs;
    rs.Configure(48000, 1, 0);
    const float f[2] = {0.25f, 0.25f};
    std::vector<float> out;
    rs.Process(f, 2, &out);
    Check(out.size() == 2 && out[0] == 0.25f && out[1] == 0.25f, "mono: both ears");
  }
  {  // Drift buffer: silent until 20 ms, then steady; a writer 0.1 % fast or slow (real clocks: about 0.01 %) stays near
     // 20 ms.
    newlink::DriftBuffer b;
    std::vector<float> block(480 * 2, 0.1f), mix(480 * 2);
    b.Push(block.data(), 480);
    std::fill(mix.begin(), mix.end(), 0.0f);
    Check(!b.MixInto(mix.data(), 480) && mix[0] == 0, "drift: waits for 20 ms");
    b.Push(block.data(), 480);
    Check(b.MixInto(mix.data(), 480) && std::fabs(mix[0] - 0.1f) < 1e-6, "drift: plays once 20 ms are queued");
    std::vector<float> fast(481 * 2, 0.1f), slow(479 * 2, 0.1f);
    for (int i = 0; i < 2000; i++) { b.Push(fast.data(), i % 2 ? 481 : 480); std::fill(mix.begin(), mix.end(), 0.0f); b.MixInto(mix.data(), 480); }
    std::printf("      level after a fast writer: %zu frames\n", b.level());
    Check(b.level() < 1800, "drift: a fast writer does not pile up");
    bool gaps = false;
    for (int i = 0; i < 2000; i++) { b.Push(slow.data(), i % 2 ? 479 : 480); std::fill(mix.begin(), mix.end(), 0.0f); if (!b.MixInto(mix.data(), 480)) gaps = true; }
    std::printf("      level after a slow writer: %zu frames\n", b.level());
    Check(!gaps, "drift: a slow writer never runs dry");
  }
  {  // The outputs captured: never the one the headset microphone plays on.
    using V = std::vector<size_t>;
    const std::string cable = "CABLE Input (VB-Audio Virtual Cable)";
    std::vector<newlink::AudioOutput> o = {{"a", "Speakers (Realtek)", true, true}, {"b", cable, false, false},
                                           {"c", "Headphones (USB)", true, false}};
    Check(newlink::ChooseOutputs(o, "", cable) == V{0, 2}, "outputs: automatic takes those that play");
    Check(newlink::ChooseOutputs(o, "off", cable).empty(), "outputs: off");
    Check(newlink::ChooseOutputs(o, "headphones|Speakers (Realtek)|usb", cable) == V{2, 0}, "outputs: picked by name, once each");
    Check(newlink::ChooseOutputs(o, cable + "|Headphones (USB)", "vb-audio virtual cable") == V{2}, "outputs: picked with the microphone's");
    Check(newlink::ChooseOutputs(o, "", "Speakers (Realtek)") == V{2}, "outputs: microphone on a hardware output that plays");
    // Outputs picked by hand are never replaced by others (a voice chat kept on the headphones went to the headset).
    Check(newlink::ChooseOutputs(o, cable, cable).empty(), "outputs: only the microphone's picked, nothing else sent");
    Check(newlink::ChooseOutputs(o, "Unplugged", cable).empty(), "outputs: a picked output that is absent stays silent");
    // The microphone leaves the cable picked as sound source.
    const std::string steam = "Speakers (Steam Streaming Microphone)";
    const std::vector<std::string> names = {"Speakers (Realtek)", cable, steam};
    Check(newlink::ChooseMicDevice(names, "", "") == steam && newlink::ChooseMicDevice(names, "off", "").empty(), "microphone: found, or off");
    Check(newlink::ChooseMicDevice(names, "", steam) == cable, "microphone: the next cable");
    Check(newlink::ChooseMicDevice({cable}, "", cable).empty(), "microphone: no other cable, none");
    Check(newlink::ChooseMicDevice(names, cable, "Speakers (Realtek)|" + cable).empty(), "microphone: picked by hand on the sound source, none");
    Check(newlink::ChooseMicDevice(names, cable, "off") == cable && newlink::ChooseMicDevice(names, cable, "") == cable, "microphone: picked by hand");
    o[0] = {"a", "Speakers (Realtek)", false, false};
    o[2].playing = false;
    o[1].is_default = true;
    Check(newlink::ChooseOutputs(o, "", cable).empty(), "outputs: the default is the microphone's, nothing sent");
    Check(newlink::ChooseOutputs(o, "", "") == V{1}, "outputs: the default cable is sent when no microphone plays on it");
  }
  {  // Windows' default device, after a virtual cable was enabled (cable_switch.cpp).
    const std::vector<std::wstring> ids = {L"in", L"out"};
    Check(TookDefault(L"speakers", L"in", ids), "cable: it became the default, the previous one comes back");
    Check(!TookDefault(L"speakers", L"speakers", ids) && !TookDefault(L"speakers", L"headphones", ids), "cable: a default that is not the cable is left alone");
    const std::wstring now[2][3] = {{L"in", L"speakers", L"in"}, {L"", L"out", L"microphone"}};
    Check(HeldDefaults(now, ids) == (1u | 4u | 16u) && HeldDefaults(now, {L"other"}) == 0, "cable: the defaults it held are known");
    Check(!TookDefault(L"", L"out", ids) && !TookDefault(L"out", L"in", ids), "cable: no previous default to put back");
  }
  std::printf(failures ? "%d failed\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
