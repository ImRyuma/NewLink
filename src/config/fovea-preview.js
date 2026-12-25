// Preview of edge compression and the foveated encoder in the app: the mapping the driver and the headset use
// (stream/src/nl_protocol.h EdgeWarp, stream/driver/server.h Warp) applied to a picture drawn by the app, so that the
// sharp zone and the blur left at the borders show as they will in the headset, for the size and quality chosen.
// Works in Node (require) and in the browser (window.NewLinkFoveaPreview).
(function (root, factory) {
  if (typeof module === "object" && module.exports) module.exports = factory();
  else root.NewLinkFoveaPreview = factory();
})(typeof self !== "undefined" ? self : this, function () {
  "use strict";

  /**
   * The driver's warp for a picture of `sent` px encoded from a `render` px one, borders at `quality` percent
   * (server.h Warp: the zone as large as keeps it 1:1, at least 10 %). null: no compression (sent >= render).
   */
  function warp(sent, render, quality) {
    const r = sent / render, e = quality / 100;
    if (!(r > 0 && r < 1 && e > 0 && e <= 1)) return null;
    let c = e < 1 ? (2 * r - 1 - e) / (1 - e) : 0;
    if (c < 0.1) c = 0.1;
    if (!(c < 1)) return null;
    let k = r / (c + (1 - c) * (1 + e) / 2);
    if (k > 0.999 && k < 1.001) k = 1;
    if (k > 1.0001) return null;   // never stretch the centre
    return { center: c, edge: e, h: c / 2, k, r };
  }

  /**
   * The driver's warp at the preview's own size: N px shown, round(N * sent / render) px encoded, so that the zone
   * stays exactly 1:1 there too (a scale a hair off resampled the zone and blurred it at some settings).
   */
  function fit(sent, render, quality, N) {
    const M = Math.round(N * Math.min(1, sent / render));
    return M < N ? warp(M, N, quality) : null;
  }

  /**
   * EdgeWarp::Align: the zone position nearest c where the zone is copied pixel for pixel (a whole, even number of
   * pixels between the encoded and the full picture), else both resamplings interpolate and the zone goes soft.
   */
  function align(w, c, px) {
    if (!w || w.k !== 1 || px <= 0 || w.edge >= 1) return c;
    const step = 4 / (px * (1 - w.edge)), snapped = w.h + Math.round((c - w.h) / step) * step;
    return snapped > w.h && snapped < 1 - w.h ? snapped : c;
  }

  const middle = (w, c) => w.k * w.h + w.k * (c - w.h) * (1 + w.edge) / 2;
  const sideQ = (w, c, s) => (w.edge * w.k - w.k) / (2 * ((s > 0 ? 1 - c : c) - w.h));

  /** EdgeWarp::Forward: encoded position (0..1) of the full-picture position u, zone at c. */
  function forward(w, u, c) {
    const s = u < c ? -1 : 1, q = sideQ(w, c, s);
    const d = Math.abs(u - c), t = Math.max(d - w.h, 0);
    return (middle(w, c) + s * (w.k * Math.min(d, w.h) + w.k * t + q * t * t)) / w.r;
  }

  /** EdgeWarp::Inverse: full-picture position of the encoded position v, zone at c. */
  function inverse(w, v, c) {
    const G = v * w.r - middle(w, c), s = G < 0 ? -1 : 1, g = Math.abs(G), q = sideQ(w, c, s);
    let d = g / w.k;
    if (g > w.k * w.h) { const g2 = g - w.k * w.h; d = w.h + 2 * g2 / (w.k + Math.sqrt(Math.max(w.k * w.k + 4 * q * g2, 0))); }
    return c + s * d;
  }

  /** Encoded pixels per full-picture pixel at u (k in the zone, falling to edge * k at the borders). */
  function density(w, u, c) {
    const s = u < c ? -1 : 1, t = Math.max(Math.abs(u - c) - w.h, 0);
    return w.k + 2 * sideQ(w, c, s) * t;
  }

  /** Mip chain of a square RGBA picture (box filter), for sampling it shrunk without aliasing as the GPU does. */
  function mips(data, size) {
    const out = [{ size, data }];
    while (out[out.length - 1].size > 1) {
      const p = out[out.length - 1], n = Math.max(1, p.size >> 1), d = new Float32Array(n * n * 4);
      for (let y = 0; y < n; y++)
        for (let x = 0; x < n; x++)
          for (let ch = 0; ch < 4; ch++) {
            const at = (xx, yy) => p.data[(Math.min(yy, p.size - 1) * p.size + Math.min(xx, p.size - 1)) * 4 + ch];
            d[(y * n + x) * 4 + ch] = (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) / 4;
          }
      out.push({ size: n, data: d });
    }
    return out;
  }

  // Bilinear sample of level `l` at (x, y) in 0..1, added to `o` with weight `wt`.
  function bilinear(l, x, y, o, wt) {
    const S = l.size, fx = Math.min(Math.max(x * S - 0.5, 0), S - 1), fy = Math.min(Math.max(y * S - 0.5, 0), S - 1);
    const x0 = Math.floor(fx), y0 = Math.floor(fy), x1 = Math.min(x0 + 1, S - 1), y1 = Math.min(y0 + 1, S - 1);
    const ax = fx - x0, ay = fy - y0, d = l.data;
    for (let ch = 0; ch < 3; ch++) {
      const a = d[(y0 * S + x0) * 4 + ch] * (1 - ax) + d[(y0 * S + x1) * 4 + ch] * ax;
      const b = d[(y1 * S + x0) * 4 + ch] * (1 - ax) + d[(y1 * S + x1) * 4 + ch] * ax;
      o[ch] += wt * (a * (1 - ay) + b * ay);
    }
  }

  /**
   * The picture as the headset shows it: `levels` (mips of the source, levels[0].size = N) squeezed by the PC
   * (trilinear, as server.cpp kWarpHlsl), then expanded back (bilinear, as the headset app). w: fit() for this N, or
   * null; cx, cy: the zone's centre (0.5 0.5 in the middle), aligned as both ends do. Returns N * N RGBA bytes.
   */
  function simulate(levels, w, cx = 0.5, cy = 0.5) {
    const N = levels[0].size, out = new Uint8ClampedArray(N * N * 4), px = [0, 0, 0];
    if (!w) {
      for (let i = 0; i < out.length; i++) out[i] = (i & 3) === 3 ? 255 : levels[0].data[i];
      return out;
    }
    const M = Math.round(N * w.r), enc = { size: M, data: new Float32Array(M * M * 4) };
    cx = align(w, cx, N);
    cy = align(w, cy, N);
    // Per axis (the mapping is separable): where each encoded pixel reads the full picture, and over how many pixels.
    const ux = [], fx = [], uy = [], fy = [];
    for (let i = 0; i < M; i++) {
      const v = (i + 0.5) / M;
      ux[i] = inverse(w, v, cx); fx[i] = 1 / density(w, ux[i], cx);
      uy[i] = inverse(w, v, cy); fy[i] = 1 / density(w, uy[i], cy);
    }
    const top = levels.length - 1;
    for (let j = 0; j < M; j++)
      for (let i = 0; i < M; i++) {
        const lod = Math.min(Math.max(Math.log2(Math.max(fx[i], fy[j])), 0), top), l0 = Math.floor(lod), a = lod - l0;
        px[0] = px[1] = px[2] = 0;
        bilinear(levels[l0], ux[i], uy[j], px, 1 - a);
        if (a > 0) bilinear(levels[Math.min(l0 + 1, top)], ux[i], uy[j], px, a);
        const o = (j * M + i) * 4;
        enc.data[o] = px[0]; enc.data[o + 1] = px[1]; enc.data[o + 2] = px[2]; enc.data[o + 3] = 255;
      }
    const vx = [], vy = [];
    for (let p = 0; p < N; p++) { vx[p] = forward(w, (p + 0.5) / N, cx); vy[p] = forward(w, (p + 0.5) / N, cy); }
    for (let y = 0; y < N; y++)
      for (let x = 0; x < N; x++) {
        px[0] = px[1] = px[2] = 0;
        bilinear(enc, vx[x], vy[y], px, 1);
        const o = (y * N + x) * 4;
        out[o] = px[0]; out[o + 1] = px[1]; out[o + 2] = px[2]; out[o + 3] = 255;
      }
    return out;
  }

  return { warp, fit, align, forward, inverse, density, mips, simulate };
});
