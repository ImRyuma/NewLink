// Moving from button to button in the panel (thumb swipes, microgestures.h). Plain C++: stream/tools/panel_step_test.cpp
// checks it on the PC.
#pragma once
#include <cmath>
#include <vector>

struct StepRect { float x, y, w, h; };

// The rectangle to go to from the point (x, y) in the direction (dx, dy), one of them 0 and the other 1 or -1: the
// nearest one that way, those in line first; none further aside than half the way ahead. -1: there is none.
inline int StepTo(const std::vector<StepRect>& rects, float x, float y, int dx, int dy) {
  int best = -1;
  float best_cost = 0;
  for (size_t i = 0; i < rects.size(); i++) {
    const StepRect& r = rects[i];
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) continue;   // already there
    const float ahead = dx ? (r.x + r.w / 2 - x) * float(dx) : (r.y + r.h / 2 - y) * float(dy);
    const float p = dx ? y : x, lo = dx ? r.y : r.x, hi = dx ? r.y + r.h : r.x + r.w;
    const float aside = p < lo ? lo - p : p > hi ? p - hi : 0;
    if (ahead < 1 || 2 * aside > ahead) continue;
    const float cost = ahead + 2 * aside;
    if (best < 0 || cost < best_cost) { best = int(i); best_cost = cost; }
  }
  return best;
}
