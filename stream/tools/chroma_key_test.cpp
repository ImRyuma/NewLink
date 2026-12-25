// chroma_key_test: the headset's chroma key (headset/src/chroma_key.h) hides the chosen colour, keeps the others, and
// its settings come back from the file they are kept in.
#include <cstdio>
#include <initializer_list>

#include "../headset/src/chroma_key.h"
#include "../headset/src/menu_settings.h"

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

int main() {
  const ChromaKey green = ChromaKey::Make(120, 40), black = ChromaKey::Make(ChromaKey::kBlack, 40);
  Check(green.rgb[0] == 0 && green.rgb[1] == 1 && green.rgb[2] == 0, "hue 120 is green");
  const ChromaKey magenta = ChromaKey::Make(300, 40);
  Check(magenta.rgb[0] == 1 && magenta.rgb[1] == 0 && magenta.rgb[2] == 1, "hue 300 is magenta");

  bool self = true, greys = true;
  for (int hue = 0; hue < 360; hue += 15)
    for (int tolerance = 5; tolerance <= 80; tolerance += 5) {
      const ChromaKey k = ChromaKey::Make(hue, tolerance);
      self = self && k.Alpha(k.rgb[0], k.rgb[1], k.rgb[2]) == 0;
      for (float g : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) greys = greys && k.Alpha(g, g, g) == 1;
    }
  Check(self, "every hue hides itself");
  Check(greys, "no hue hides black, greys or white up to 80 %");
  Check(green.Alpha(0.05f, 0.85f, 0.08f) == 0, "a slightly darker green is hidden");
  Check(green.Alpha(0, 0, 1) == 1 && green.Alpha(1, 0, 1) == 1 && green.Alpha(0.8f, 0.6f, 0.5f) == 1 &&
            green.Alpha(0.3f, 0.5f, 0.2f) == 1, "green keeps blue, magenta, skin and foliage");
  Check(black.Alpha(0, 0, 0) == 0 && black.Alpha(0.05f, 0.05f, 0.05f) == 0, "black hides black and the codec's near black");
  Check(black.Alpha(0.2f, 0.2f, 0.2f) == 1 && black.Alpha(0, 0, 0.5f) == 1, "black keeps dark grey and dark blue");
  const float edge = green.Alpha(0.2f, 0.8f, 0.2f);
  Check(edge > 0 && edge < 1, "between the two, the edge is soft");

  const char* file = "chroma_key_test.txt";
  std::remove(file);
  MenuSettings a, b;
  a.key = 1;
  a.key_color = ChromaKey::kBlack;
  a.key_tolerance = 65;
  Check(a.Save(file), "settings saved");
  b.Load(file);
  Check(b.key == 1 && b.key_color == ChromaKey::kBlack && b.key_tolerance == 65, "settings read back");
  std::remove(file);
  std::printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
