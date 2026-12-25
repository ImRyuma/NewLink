// Checks how thumb swipes move between the buttons of the headset's panel (stream/headset/src/panel_step.h).
#include "../headset/src/panel_step.h"

#include <cstdio>

int main() {
  // The menu over a game: the connection button, two rows of choices, then the two buttons at the bottom.
  const std::vector<StepRect> menu = {{350, 44, 340, 48},  {400, 300, 100, 56}, {510, 300, 100, 56}, {620, 300, 100, 56},
                                      {400, 384, 160, 56}, {570, 384, 150, 56}, {100, 668, 320, 64}, {900, 668, 280, 64}};
  const struct { float x, y; int dx, dy, want; const char* what; } cases[] = {
      {450, 328, 1, 0, 2, "right: the next choice, not the one after"},
      {560, 328, -1, 0, 1, "left: back"},
      {450, 328, -1, 0, -1, "left at the first choice: stays"},
      {560, 328, 0, 1, 4, "down: the row below, in line"},
      {670, 328, 0, 1, 5, "down from the last choice"},
      {480, 412, 0, 1, 6, "down to the bottom buttons"},
      {260, 700, 1, 0, 7, "right along the bottom"},
      {560, 328, 0, -1, 0, "up to the top"},
      {640, 400, 1, 0, -1, "right at the last choice: stays"},
      {640, 700, 0, 1, -1, "nothing below"},
  };
  int failed = 0;
  for (const auto& c : cases) {
    const int got = StepTo(menu, c.x, c.y, c.dx, c.dy);
    std::printf("%s %s: %d, expected %d\n", got == c.want ? "ok  " : "FAIL", c.what, got, c.want);
    failed += got != c.want;
  }
  return failed ? 1 : 0;
}
