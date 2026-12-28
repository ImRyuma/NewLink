// warp_test: checks the edge compression with a moving centre (nl_protocol.h, EdgeWarp::Forward / Inverse), which the
// PC (warp shader) and the headset (display shader) must agree on: both ends of the picture stay at both ends, the
// centre zone stays 1:1, the mapping goes back and forth unchanged and never folds, and c = 0.5 is the mirrored
// mapping of before.
#include <cmath>
#include <cstdio>
#include <initializer_list>

#include "../src/nl_protocol.h"
#include "../src/oval_warp.h"
#include "../src/video_encoder.h"

using nlp::EdgeWarp;

static int failures = 0;
static void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

// The mapping before the centre could move (the headset shader's Warp1), for c = 0.5.
static float Mirrored(const EdgeWarp& w, float x) {
  const float u = std::fabs(x - 0.5f), t = u > w.h ? u - w.h : 0.0f;
  const float g = w.k * (u < w.h ? u : w.h) + w.k * t + w.q * t * t;
  return 0.5f + (x < 0.5f ? -1.0f : 1.0f) * g / w.r;
}

// The oval shape (oval_warp.h), the very text of both shaders: back and forth, sides on sides, no fold, a round zone.
static void Oval(float r, float e) {
  const EdgeWarp w = EdgeWarp::Make(std::fmax(0.1f, EdgeWarp::CenterForOneToOne(e, r)), e, r);
  float back = 0, sides = 0, least = 1e9f, grid = 0, jump = 0, lu = 0, lv = 0, bu = 0, bv = 0;
  for (float c0 : {0.5f, 0.0f, 0.35f, 1.0f})
    for (float c1 : {0.5f, 0.2f, 0.7f}) {
      const float cx = w.ClampCenter(c0), cy = w.ClampCenter(c1);
      auto to = [&](float u, float v, float* x, float* y) {
        const float s = nlp::oval::OvalScale(u - cx, v - cy, cx, cy, w.h, w.k, w.edge, r, false);
        *x = cx + (u - cx) * s;
        *y = cy + (v - cy) * s;
      };
      const int n = 256;
      for (int j = 0; j <= n; j++)
        for (int i = 0; i <= n; i++) {
          const float u = float(i) / n, v = float(j) / n;
          float x, y, x1, y1, x2, y2;
          to(u, v, &x, &y);
          const float s = nlp::oval::OvalScale(x - cx, y - cy, cx, cy, w.h, w.k, w.edge, r, true);
          const float miss = std::fmax(std::fabs(cx + (x - cx) * s - u), std::fabs(cy + (y - cy) * s - v));
          if (miss > back) { back = miss; bu = u; bv = v; }
          // A border point lands on the encoded border, and nothing lands outside.
          const float in = std::fmin(std::fmin(x, 1 - x), std::fmin(y, 1 - y));
          if (i == 0 || j == 0 || i == n || j == n) sides = std::fmax(sides, std::fabs(in));
          else least = std::fmin(least, in > 0 ? 1.0f : -1.0f);
          if (i == n || j == n) continue;
          const float du = 1e-3f;
          to(u + du, v, &x1, &y1);
          to(u, v + du, &x2, &y2);
          const float j2 = ((x1 - x) * (y2 - y) - (x2 - x) * (y1 - y)) / (du * du) * r * r;
          if (j2 < least) { least = j2; lu = u; lv = v; }
          // The headset interpolates over a 64 x 64 grid (kWarpGrid): how far off, in 1472 px encoded pixels.
          if (i % 4 == 2 && j % 4 == 2 && std::hypot(u - 0.5f, v - 0.5f) < 0.5f) {
            const float g = 1 / 128.0f;
            to(u - g, v + g, &x1, &y1);
            to(u + g, v - g, &x2, &y2);
            const float off = std::hypot((x1 + x2) / 2 - x, (y1 + y2) / 2 - y) * 1472;
            if (cx == 0.5f && cy == 0.5f) grid = std::fmax(grid, off);
            jump = std::fmax(jump, off);
          }
        }
    }
  std::printf("      oval r %.3f e %.2f: zone %.2f, back off by %.1e at %.2f %.2f, sides off by %.1e, least density %.3f at %.2f %.2f, grid off by %.2f px (%.2f off centre)\n",
              r, e, w.h * 2, back, bu, bv, sides, least, lu, lv, grid, jump);
  Check(back < 2e-4f, "oval: encoded and back gives the same point");
  Check(sides < 1e-4f, "oval: the picture's sides stay on the sides");
  Check(least > 0, "oval: never folds");
  Check(nlp::oval::OvalScale(w.h * 0.6f, w.h * 0.7f, 0.5f, 0.5f, w.h, w.k, w.edge, r, false) == w.k / r, "oval: the zone keeps the centre's density");
}

int main() {
  const float r = 0.75f, e = 0.25f;
  const EdgeWarp w = EdgeWarp::Make(EdgeWarp::CenterForOneToOne(e, r), e, r);
  std::printf("      centre zone %.3f of the picture, k %.4f, centre kept within %.3f..%.3f\n", w.center, w.k,
              w.ClampCenter(0), w.ClampCenter(1));
  Check(w.on && std::fabs(w.k - 1) < 1e-4f, "the centre zone is 1:1");
  float same = 0;
  for (int i = 0; i <= 1000; i++) same = std::fmax(same, std::fabs(w.Forward(i / 1000.0f, 0.5f) - Mirrored(w, i / 1000.0f)));
  Check(same < 1e-5f, "centred, it is the mirrored mapping of before");
  // The gaze put in the encoded picture is what the headset shows where the eyes look.
  bool look = true;
  for (float x : {0.05f, 0.4f, 0.55f, 0.9f})
    for (float y : {0.1f, 0.5f, 0.8f}) {
      const float c[2] = {0.55f, 0.48f}, u[2] = {x, y};
      float v[2];
      nlp::oval::ToEncoded(w, true, c, u, v);
      const float back = nlp::oval::OvalScale(v[0] - c[0], v[1] - c[1], c[0], c[1], w.h, w.k, w.edge, w.r, true);
      look = look && std::fabs(c[0] + (v[0] - c[0]) * back - x) < 1e-3f && std::fabs(c[1] + (v[1] - c[1]) * back - y) < 1e-3f;
      nlp::oval::ToEncoded(w, false, c, u, v);
      look = look && std::fabs(w.Inverse(v[0], c[0]) - x) < 1e-3f && std::fabs(w.Inverse(v[1], c[1]) - y) < 1e-3f;
      nlp::oval::ToEncoded(EdgeWarp(), true, c, u, v);
      look = look && std::fabs(v[0] - x) < 1e-5f && std::fabs(v[1] - y) < 1e-5f;
    }
  Check(look, "the gaze lands on the same point of the encoded picture, round, square and without edge compression");
  bool ends = true, monotonic = true, one_to_one = true, density = true;
  float worst = 0, min_slope = 1e9f;
  for (float c0 : {0.0f, 0.2f, 0.35f, 0.5f, 0.6f, 0.75f, 1.0f}) {
    const float c = w.ClampCenter(c0);
    ends = ends && std::fabs(w.Forward(0, c)) < 1e-5f && std::fabs(w.Forward(1, c) - 1) < 1e-5f;
    float prev = -1;
    for (int i = 0; i <= 2000; i++) {
      const float u = i / 2000.0f, v = w.Forward(u, c);
      worst = std::fmax(worst, std::fabs(w.Inverse(v, c) - u));
      if (v <= prev) monotonic = false;
      if (i) min_slope = std::fmin(min_slope, (v - prev) * 2000.0f);
      prev = v;
    }
    // Inside the zone one picture pixel is one encoded pixel (slope k / r in 0..1 units, times r encoded size).
    const float du = 0.001f;
    for (float d : {-w.h + du, 0.0f, w.h - du - du}) {
      const float slope = (w.Forward(c + d + du, c) - w.Forward(c + d, c)) / du * r;
      one_to_one = one_to_one && std::fabs(slope - 1) < 1e-2f;
    }
    // The border density is e times the centre's on both sides.
    const float sl = (w.Forward(du, c) - w.Forward(0, c)) / du * r, sr = (w.Forward(1, c) - w.Forward(1 - du, c)) / du * r;
    density = density && std::fabs(sl - e) < 0.02f && std::fabs(sr - e) < 0.02f;
  }
  std::printf("      round trip off by %.2e at most, smallest density %.3f\n", worst, min_slope * r);
  Check(ends, "both ends of the picture stay at both ends, wherever the centre is");
  Check(worst < 1e-4f, "encoded and back gives the same point");
  Check(monotonic, "the mapping never folds");
  Check(one_to_one, "the centre zone stays 1:1 where it moves");
  Check(density, "the border density stays as set on both sides");
  Check(std::fabs(nlp::FoveaCoord(255) - 1) < 1e-6f && nlp::FoveaCoord(0) == 0, "the centre byte covers 0..1");
  for (float ratio : {1472 / 2208.0f, 1856 / 2208.0f, 0.5f})
    for (float border : {0.1f, 0.25f, 0.7f}) Oval(ratio, border);
  {
    // The ring that shows the foveated encoder's zone: around the best quality of its QP map, within the picture.
    using namespace newlink;
    constexpr int kSize = 1792, kBlock = 32, kSide = kSize / kBlock;
    EncoderConfig c;
    c.width = c.height = kSize;
    c.zone_qp = -6;
    c.edge_qp = 6;
    const float zone[4] = {0.45f, 0.2f, 0.7f, 0.45f};
    int8_t map[kSide * kSide];
    BuildZoneQpMap(c, zone, kBlock, kSide, kSide, map);
    D3D11_RECT d[kZoneDots];
    bool on_edge = ZoneDots(zone, kSize, d) == kZoneDots;
    for (const D3D11_RECT& r : d) {
      const float x = (r.left + r.right) / 2.0f, y = (r.top + r.bottom) / 2.0f, mx = 0.575f * kSize, my = 0.325f * kSize;
      const auto qp = [&](float k) { return map[int(my + (y - my) * k) / kBlock * kSide + int(mx + (x - mx) * k) / kBlock]; };
      on_edge = on_edge && qp(0.8f) == -6 && qp(1.6f) > -6;
    }
    Check(on_edge, "the ring goes around the best quality of the QP map");
    const float corner[4] = {-0.1f, -0.1f, 0.1f, 0.1f};
    const int n = ZoneDots(corner, kSize, d);
    bool inside = n > 0 && n < kZoneDots;
    for (int i = 0; i < n; i++) inside = inside && d[i].left >= 0 && d[i].top >= 0 && d[i].right <= kSize && d[i].bottom <= kSize;
    Check(inside, "looking at a corner, only the dots in the picture are painted");
  }
  std::printf(failures ? "%d failed\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
