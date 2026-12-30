// The round shape of the edge compression (nl_protocol.h, EdgeWarp, gives the sizes): instead of squeezing each axis on
// its own, which shows as a sharp square, a point is drawn towards the zone's centre by a factor that depends on one
// distance, 0 at the centre and 1 all along the picture's border: n^2 = x^2 + y^2 - x^2 y^2 with x and y counted in
// sides (Fernandez Guasti's squircle). Its rings are round in the middle and take the picture's shape on the way out,
// with no edge anywhere. Straight ahead, sizes and densities are EdgeWarp's, but the fall starts gently (a smoothstep).
//
// One text for the PC's shader (HLSL), the headset's (GLSL ES 3) and C++ (the test): NL_SHARED keeps it as source too.
#pragma once
#include <algorithm>
#include <cmath>

#include "nl_protocol.h"

namespace nlp::oval {
using std::abs;
using std::max;
using std::min;
using std::sqrt;

#define NL_INLINE inline   // reserved in GLSL
#define NL_SHARED(...)                              \
  inline constexpr char kSource[] = "#define NL_INLINE\n" #__VA_ARGS__ "\n";   \
  __VA_ARGS__

// OvalScale: (dx, dy) goes from the zone's centre (cx, cy) to a point of the full picture or, undo, of the encoded one,
// both 0..1. What to multiply it by to get the other; the centre is at the same place in both. h, k, e, r: EdgeWarp's.
NL_SHARED(
NL_INLINE float OvalFall(float t, float e) { return t - (1.0f - e) * t * t * t * (1.0f - 0.5f * t); }

NL_INLINE float OvalScale(float dx, float dy, float cx, float cy, float h, float k, float e, float r, bool undo) {
  float x = dx / (dx > 0.0f ? 1.0f - cx : cx);
  float y = dy / (dy > 0.0f ? 1.0f - cy : cy);
  float zone = 2.0f * h;
  float span = 1.0f - zone;
  float sum = x * x + y * y;
  float both = x * x * y * y;
  if (!undo) {
    float n = sqrt(max(sum - both, 0.0f));
    if (n <= zone) return k / r;
    return k * (zone + span * OvalFall(min((n - zone) / span, 1.0f), e)) / (n * r);
  }
  sum *= r * r;
  both *= r * r * r * r;
  if (sum - both / (k * k) <= k * k * zone * zone) return r / k;
  float t = 0.5f;
  float f = 1.0f;
  float n = 1.0f;
  for (int i = 0; i < 8; i++) {
    n = zone + span * t;
    f = k * (zone + span * OvalFall(t, e));
    float slope = k * span * (1.0f - (1.0f - e) * t * t * (3.0f - 2.0f * t));
    float off = f * f - sum + both * n * n / (f * f);
    float rate = 2.0f * (f * slope + both * n * (span * f - n * slope) / (f * f * f));
    t = min(max(t - off / max(rate, 0.0001f), 0.0f), 1.0f);
  }
  n = zone + span * t;
  return n * r / (k * (zone + span * OvalFall(t, e)));
}
)
#undef NL_SHARED
#undef NL_INLINE

// EdgeWarp::Align for this shape: the centre nearest c where the zone is copied pixel for pixel, chroma included.
inline float Align(float c, float k, float r, int px) {
  const float step = 2.0f / (float(px) * (1 - r));
  return k == 1 ? std::round(c / step) * step : c;
}

// Where the point `u` of the full picture is in the encoded one (both 0..1), the edge compression's middle at `c`.
inline void ToEncoded(const EdgeWarp& w, bool round, const float c[2], const float u[2], float out[2]) {
  const float s = w.on && round ? OvalScale(u[0] - c[0], u[1] - c[1], c[0], c[1], w.h, w.k, w.edge, w.r, false) : 1;
  for (int a = 0; a < 2; a++) out[a] = w.on && !round ? w.Forward(u[a], c[a]) : c[a] + (u[a] - c[a]) * s;
}
}  // namespace nlp::oval
