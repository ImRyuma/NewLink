// newlink_desktop --runtime: streams the pictures of NewLink's OpenXR runtime (runtime_stream.cpp).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

// The headset microphone, shared with desktop mode (desktop.cpp).
// Output it plays into, from --mic: "" the first virtual audio cable (FindVirtualCable), "off" none, else that name.
std::string MicOutput(const std::string& option);
// A kMicrophone message as 48 kHz stereo samples for AudioPlayback::Push (mono doubled); empty when malformed.
std::vector<int16_t> MicStereo(const uint8_t* data, size_t size);

// The settings NewLink changes while it streams (engine.js writeStreamLive, "key=N" lines), "" when it wrote none, and
// one of them (`missing` when it is not there).
std::string LiveSettings();
int LiveSetting(const std::string& text, const std::string& key, int missing);

struct RuntimeStreamOptions {
  std::string host, audio;
  std::string mic;              // the headset microphone's output: "" the first virtual audio cable, "off", or a name
  int eye_size = 1472;          // per eye, render size (square, multiple of 16)
  int encode_size = 0;          // per eye, smaller than eye_size: the headset scales the picture up (0: eye_size)
  int warp_edge_pct = 0;        // with it, density at the picture's border relative to its centre's (0: plain scaling)
  int bitrate_kbps = 60000;     // per eye
  int fps = 0;                  // display rate asked of the headset; 0 keeps its own (a Quest starts at 72 Hz)
  DWORD parent = 0;
};

int RunRuntimeStream(const RuntimeStreamOptions& o);
