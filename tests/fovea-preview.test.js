"use strict";
const assert = require("assert");
const fp = require("../src/config/fovea-preview");
const { warpEncodeSize } = require("../src/service/engine");

module.exports = [
  ["the foveated encoder's sizes are the driver's (stream/tools/fovea_test.cpp)", () => {
    assert.deepStrictEqual(fp.inset(2592, 30, 40), { low: 1040, inset: 944, width: 2000, height: 1040 });
    assert.deepStrictEqual(fp.inset(3120, 30, 40), { low: 1248, inset: 1136, width: 2400, height: 1248 });
    assert.strictEqual(fp.inset(1000, 80, 70), null, "nothing to gain");
  }],
  ["the preview's warp is the driver's: a 1:1 zone, and the PC and headset mappings undo each other", () => {
    const sent = warpEncodeSize(2208, { edgePreset: "custom", edgeSize: 30, edgeQuality: 25 });
    const w = fp.warp(sent, 2208, 25);
    assert.strictEqual(w.k, 1, "the zone is kept 1:1");
    assert.ok(Math.abs(w.center - 0.3) < 0.01, "a 30 % zone, got " + w.center);
    for (const c of [0.3, 0.5, 0.7])
      for (let x = 0.01; x < 1; x += 0.07)
        for (let y = 0.01; y < 1; y += 0.07) {
          const dx = x - c, dy = y - 0.5, s = fp.scale(w, dx, dy, c, 0.5, false);
          assert.ok(Math.abs(s * fp.scale(w, dx * s, dy * s, c, 0.5, true) - 1) < 1e-3, `there and back at ${x} ${y}, zone at ${c}`);
        }
    assert.strictEqual(fp.warp(2208, 2208, 25), null, "no compression when the whole picture is sent");
  }],
  ["the simulated picture keeps the zone sharp and blurs the borders", () => {
    const N = 64, src = new Float32Array(N * N * 4);
    for (let i = 0; i < N * N; i++) { const v = ((i % N) + Math.floor(i / N)) % 2 ? 255 : 0; src.set([v, v, v, 255], i * 4); }
    const out = fp.simulate(fp.mips(src, N), fp.warp(40, 64, 10));
    // Contrast between neighbours of the checkerboard: high in the middle, almost none at the border.
    const contrast = (x, y) => Math.abs(out[(y * N + x) * 4] - out[(y * N + x + 1) * 4]);
    assert.ok(contrast(32, 32) > 150, "sharp zone, got " + contrast(32, 32));
    assert.ok(contrast(1, 32) < 40, "blurred border, got " + contrast(1, 32));
    assert.strictEqual(fp.simulate(fp.mips(src, N), null)[0], src[0], "without compression, the picture as it is");
  }],
  ["the zone is copied pixel for pixel at every size and quality", () => {
    const N = 320, src = new Float32Array(N * N * 4);
    for (let i = 0; i < N * N; i++) { const v = ((i % N) + Math.floor(i / N)) % 2 ? 255 : 0; src.set([v, v, v, 255], i * 4); }
    const levels = fp.mips(src, N);
    for (let size = 15; size <= 50; size += 2.5)
      for (const quality of [10, 25, 40, 55, 70]) {
        const sent = Math.ceil(2208 * (size / 100 + (1 - size / 100) * (1 + quality / 100) / 2) / 16) * 16;
        const w = fp.fit(Math.min(sent, 2208), 2208, quality, N);
        if (!w) continue;
        const out = fp.simulate(levels, w);
        for (const p of [N / 2 - 3, N / 2, N / 2 + 2])
          assert.strictEqual(out[(p * N + p) * 4], src[(p * N + p) * 4], `zone pixel ${p} at size ${size}, quality ${quality}`);
      }
  }],
];
