// Which pixels of a game's picture are the key colour and show the real room instead. The display shader (main.cpp,
// KeyAlpha) does the same sum; chroma_key_test checks this one.
#pragma once
#include <algorithm>
#include <cmath>

struct ChromaKey {
  static constexpr int kBlack = -1;
  float rgb[3];                       // sRGB-encoded, as the picture
  float y, cb, cr;                    // the same colour, brightness and tint apart
  float y_weight;                     // how much brightness counts: little for a tint (shadows on a green wall), all for black
  float from, to;                     // distances: transparent up to `from`, opaque past `to`

  // color: hue in degrees, or kBlack. tolerance: percent.
  static ChromaKey Make(int color, int tolerance) {
    ChromaKey k{};
    const bool black = color == kBlack;
    if (!black)
      for (int i = 0; i < 3; i++) {   // the fully saturated colour of that hue
        const float d = std::fabs(std::fmod(color / 60.0f - 2.0f * i + 9.0f, 6.0f) - 3.0f);
        k.rgb[i] = std::clamp(2.0f - d, 0.0f, 1.0f);
      }
    Split(k.rgb[0], k.rgb[1], k.rgb[2], &k.y, &k.cb, &k.cr);
    k.y_weight = black ? 1.0f : 0.1f;
    // The tints lie 0.44 or more from grey: whites and greys stay, even at a high tolerance.
    k.from = tolerance / 100.0f * (black ? 0.2f : 0.4f);
    k.to = k.from + (black ? 0.05f : 0.1f);
    return k;
  }
  float Alpha(float r, float g, float b) const {
    float py, pcb, pcr;
    Split(r, g, b, &py, &pcb, &pcr);
    const float d = std::sqrt(y_weight * (py - y) * (py - y) + (pcb - cb) * (pcb - cb) + (pcr - cr) * (pcr - cr));
    const float t = std::clamp((d - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
  }

 private:
  static void Split(float r, float g, float b, float* y, float* cb, float* cr) {
    *y = 0.299f * r + 0.587f * g + 0.114f * b;
    *cb = 0.564f * (b - *y);
    *cr = 0.713f * (r - *y);
  }
};
