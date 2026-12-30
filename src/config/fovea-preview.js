// Preview of edge compression and the foveated encoder in the app: the mapping the driver and the headset use
// (stream/src/oval_warp.h, stream/driver/server.h Warp) applied to a picture drawn by the app, so that the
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

  /** nlp::oval::Align: the zone's centre nearest c where the zone is copied pixel for pixel. */
  function align(w, c, px) {
    const step = 2 / (px * (1 - w.r));
    return w.k === 1 ? Math.round(c / step) * step : c;
  }

  const fall = (t, e) => t - (1 - e) * t * t * t * (1 - 0.5 * t);

  /**
   * nlp::oval::OvalScale: what to multiply (dx, dy), from the zone's centre to a point of the full picture (undo: of
   * the encoded one), by to get the other. Positions are 0..1.
   */
  function scale(w, dx, dy, cx, cy, undo) {
    const { center: zone, k, edge: e, r } = w, span = 1 - zone;
    const x = dx / (dx > 0 ? 1 - cx : cx), y = dy / (dy > 0 ? 1 - cy : cy);
    let sum = x * x + y * y, both = x * x * y * y;
    if (!undo) {
      const n = Math.sqrt(Math.max(sum - both, 0));
      return n <= zone ? k / r : k * (zone + span * fall(Math.min((n - zone) / span, 1), e)) / (n * r);
    }
    sum *= r * r; both *= r ** 4;
    if (sum - both / (k * k) <= k * k * zone * zone) return r / k;
    let t = 0.5;
    for (let i = 0; i < 8; i++) {
      const n = zone + span * t, f = k * (zone + span * fall(t, e)), slope = k * span * (1 - (1 - e) * t * t * (3 - 2 * t));
      const off = f * f - sum + both * n * n / (f * f);
      const rate = 2 * (f * slope + both * n * (span * f - n * slope) / (f * f * f));
      t = Math.min(Math.max(t - off / Math.max(rate, 1e-4), 0), 1);
    }
    return (zone + span * t) * r / (k * (zone + span * fall(t, e)));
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
   * The picture as the headset shows it: `levels` (mips of the source, levels[0].size = N) squeezed by the PC and its
   * finest detail lifted outside the zone (server.cpp kWarpHlsl), then expanded back (bilinear, as the headset app).
   * w: fit() for this N, or null; cx, cy: the zone's centre, aligned as both ends do. Returns N * N RGBA bytes.
   */
  function simulate(levels, w, cx = 0.5, cy = 0.5) {
    const N = levels[0].size, out = new Uint8ClampedArray(N * N * 4), px = [0, 0, 0];
    if (!w) {
      for (let i = 0; i < out.length; i++) out[i] = (i & 3) === 3 ? 255 : levels[0].data[i];
      return out;
    }
    const M = Math.round(N * w.r), enc = { size: M, data: new Float32Array(M * M * 4) }, top = levels.length - 1;
    cx = align(w, cx, N);
    cy = align(w, cy, N);
    const U = new Float64Array(M * M), V = new Float64Array(M * M);
    for (let j = 0; j < M; j++)
      for (let i = 0; i < M; i++) {
        const dx = (i + 0.5) / M - cx, dy = (j + 0.5) / M - cy, s = scale(w, dx, dy, cx, cy, true);
        U[j * M + i] = cx + dx * s; V[j * M + i] = cy + dy * s;
      }
    for (let j = 0; j < M; j++)
      for (let i = 0; i < M; i++) {
        const p = j * M + i, qx = i + 1 < M ? p + 1 : p - 1, qy = j + 1 < M ? p + M : p - M, u = U[p], v = V[p];
        const ax = U[qx] - u, ay = V[qx] - v, bx = U[qy] - u, by = V[qy] - v;
        const lod = Math.min(Math.max(Math.log2(N * Math.max(Math.hypot(ax, ay), Math.hypot(bx, by))) - 0.5, 0), top);
        const l0 = Math.floor(lod), a = lod - l0;
        const add = (x, y, wt) => {
          bilinear(levels[l0], x, y, px, wt * (1 - a));
          if (a > 0) bilinear(levels[Math.min(l0 + 1, top)], x, y, px, wt * a);
        };
        const off = N * Math.hypot(u - cx - ((i + 0.5) / M - cx) * w.r, v - cy - ((j + 0.5) / M - cy) * w.r);
        const t = Math.min(off / 0.2, 1), lift = t * t * (3 - 2 * t);
        px[0] = px[1] = px[2] = 0;
        add(u, v, 1 + lift);
        if (lift > 0) for (const [x, y] of [[u - ax, v - ay], [u + ax, v + ay], [u - bx, v - by], [u + bx, v + by]]) add(x, y, -lift / 4);
        for (let ch = 0; ch < 3; ch++) enc.data[p * 4 + ch] = Math.min(Math.max(px[ch], 0), 255);
      }
    for (let y = 0; y < N; y++)
      for (let x = 0; x < N; x++) {
        const dx = (x + 0.5) / N - cx, dy = (y + 0.5) / N - cy, s = scale(w, dx, dy, cx, cy, false), o = (y * N + x) * 4;
        px[0] = px[1] = px[2] = 0;
        bilinear(enc, cx + dx * s, cy + dy * s, px, 1);
        out[o] = px[0]; out[o + 1] = px[1]; out[o + 2] = px[2]; out[o + 3] = 255;
      }
    return out;
  }

  /**
   * The foveated encoder's picture (stream/src/fovea.h Fovea::Make): the view of `full` px made small, `low` px square,
   * and beside it the inset, what one looks at pixel for pixel. zone, outside: percent of the view. null: nothing to gain.
   */
  function inset(full, zone, outside) {
    const up16 = (v) => Math.ceil(Math.floor(v) / 16) * 16;
    const low = up16(full * outside / 100), pixels = (n) => (low + 16 + n) * Math.max(low, n);
    let size = up16(Math.floor(full * zone / 100) * 6 / 5);
    while (size > 0 && pixels(size) > 2208 * 2208) size -= 16;
    if (size <= 0 || low >= full || size >= full || pixels(size) >= full * full) return null;
    return { low, inset: size, width: low + 16 + size, height: Math.max(low, size) };
  }

  return { inset, warp, fit, align, scale, mips, simulate };
});
