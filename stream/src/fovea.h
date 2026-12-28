// The foveated encoder's picture. Instead of the whole view at full resolution, two pictures side by side in one:
//   - the view at a low resolution, `low` px square;
//   - what one looks at, copied pixel for pixel: the inset, `inset` px square, `kGap` px to its right.
// The headset draws the first over the whole view and a disc of the second on top, where the eyes look. Nothing is
// bent, so nothing slides when the disc moves, and the low picture stays put for the encoder. The PC (server.cpp,
// kFoveaHlsl) and the headset (main.cpp) both take the sizes and places from here.
#pragma once
#include <algorithm>
#include <cstdint>

namespace nlp {
struct Fovea {
  int full = 0, low = 0, inset = 0;   // px per side; full: the view as rendered
  static constexpr int kGap = 16;     // the low picture's last column repeated: no colour of the inset leaks into its edge
  static constexpr int kMaxPixels = 2208 * 2208;   // what a PICO 4 Pro decodes for both eyes at 90 Hz

  // zone: the disc's width, outside: the low picture's, both in percent of the view. The disc shrinks where the
  // picture would pass kMaxPixels. Off when there is nothing to gain.
  static Fovea Make(int full, int zone, int outside) {
    const auto up16 = [](int v) { return (v + 15) / 16 * 16; };
    Fovea f{full, up16(full * outside / 100), up16(full * zone / 100 * 6 / 5)};
    while (f.inset > 0 && f.width() * f.height() > kMaxPixels) f.inset -= 16;
    return f.on() && f.width() * f.height() < full * full ? f : Fovea{};
  }
  bool on() const { return low > 0 && inset > 0 && low < full && inset < full; }
  int width() const { return low + kGap + inset; }
  int height() const { return std::max(low, inset); }
  // The disc, in px of the view: sharp up to Radius, then it fades into the low picture up to the inset's edge.
  float Radius() const { return inset * 5 / 12.0f; }
  // Left (or top) of the inset in the view, for the middle told by VideoHeader (kVideoFovea, 1/255 of the view). Whole
  // numbers only, so that both ends agree, and even ones, so that the half-size chroma lines up.
  int Origin(uint8_t middle) const {
    return std::clamp((middle * full + 127) / 255 - inset / 2, 0, full - inset) & ~1;
  }
};
}  // namespace nlp
