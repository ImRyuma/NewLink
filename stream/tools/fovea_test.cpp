// fovea_test: the foveated encoder's picture (src/fovea.h). The sizes the PC app shows (tests/fovea-preview.test.js has
// the same ones), the limits, and where the inset lands.
#include <cmath>
#include <cstdio>

#include "../src/fovea.h"

using nlp::Fovea;
static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

int main() {
  const Fovea a = Fovea::Make(2592, 30, 40), b = Fovea::Make(3120, 30, 40);
  Check(a.low == 1040 && a.inset == 944 && a.width() == 2000 && a.height() == 1040, "2592 px: sent as 2000 x 1040");
  Check(b.width() == 2400 && b.height() == 1248, "3120 px: sent as 2400 x 1248");
  Check(!Fovea::Make(2592, 0, 40).on() && !Fovea::Make(2592, 30, 100).on() && !Fovea::Make(1000, 80, 70).on(), "off when it gains nothing");
  bool sizes = true, places = true;
  for (int full : {1472, 1728, 2208, 2592, 3120, 3480})
    for (int zone = 15; zone <= 60; zone += 5)
      for (int outside = 20; outside <= 70; outside += 5) {
        const Fovea f = Fovea::Make(full, zone, outside);
        if (!f.on()) continue;
        sizes = sizes && f.width() % 16 == 0 && f.height() % 16 == 0 && f.width() <= 4096 && f.width() * f.height() <= Fovea::kMaxPixels;
        for (int m = 0; m < 256; m++) {
          const int o = f.Origin(uint8_t(m));
          places = places && o % 2 == 0 && o >= 0 && o + f.inset <= full;
          // Away from the borders the disc's middle is where one looks, to the pixel or two.
          const float want = m * full / 255.0f;
          if (want > f.inset / 2 + 2 && want < full - f.inset / 2 - 2) places = places && std::fabs(o + f.inset / 2 - want) <= 2;
        }
      }
  Check(sizes, "whole blocks, within what encoders and decoders take");
  Check(places, "the inset stays in the view, its middle where one looks");
  std::printf(failures ? "%d failed\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
