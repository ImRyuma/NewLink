"use strict";
const assert = require("assert");
const { loadPresets, applyPreset, matchPreset } = require("../src/presets/presets");
const { loadLocales, pickLanguage, translator, missingKeys } = require("../src/i18n/i18n");
const sets = require("../src/presets/sets");
const { getPath } = require("../src/presets/presets");
const PRESET_DATA = require("../presets.json");
const MODELS = require("../src/device/models").MODELS.map((m) => m.id).concat("unknown");
// The size sent per eye.
const sent = (w, s) => require("../src/service/engine").newlinkStreamSettings(
  { edgeCompression: s["game.edgeCompression"], edgePreset: s["game.edgePreset"], edgeSize: s["game.edgeSize"], edgeQuality: s["game.edgeQuality"], resolution: "x" }, { x: { width: w } }).encodeSize || w;
const { RESOLUTIONS } = require("../src/config/resolutions");

const BASE = {
  game: { resolution: "ultra", bitrate: { hd: 100, ultra: 120 }, codec: "hevc", sharpenRate: 50, colorMode: "hsv1_4" },
  lab: {},
};

module.exports = [
  ["every preset applies and is recognised", () => {
    const presets = loadPresets();
    assert.ok(presets.length >= 3);
    for (const p of presets) {
      const s = applyPreset(BASE, p);
      assert.strictEqual(matchPreset(s, presets), p.id);
      const res = p.settings["game.resolution"];
      assert.strictEqual(s.game.bitrate[res], p.settings["game.bitrate." + res], p.id + ": bitrate of its resolution");
    }
    assert.strictEqual(BASE.game.resolution, "ultra", "applyPreset must not modify its input");
    assert.strictEqual(matchPreset(BASE, presets), null);
  }],
  ["every headset model's presets apply, are recognised and are translated", () => {
    const en = require("../locales/en.json");
    for (const m of MODELS) {
      const list = sets.presetsFor(PRESET_DATA, m);
      assert.ok(list.length >= 3, m);
      assert.strictEqual(list[0].base, "sharpest", m + ": the recommended preset comes first");
      for (const p of list) {
        const s = applyPreset(BASE, p);
        assert.strictEqual(sets.matchPreset(list, (k) => getPath(s, k)), p.id, m + ": " + p.id);
        const res = p.settings["game.resolution"];
        assert.ok(RESOLUTIONS[res] && typeof p.settings["game.bitrate." + res] === "number", m + ": " + p.id + " bitrate of its resolution");
        assert.ok(en["preset." + p.base + ".name"] && en[p.key + ".description"], m + ": " + p.key + " translated");
      }
    }
  }],
  ["an older graphics card gets a lighter recommended preset, recent ones the same as before", () => {
    const en = require("../locales/en.json"), fr = require("../locales/fr.json");
    for (const m of MODELS) {
      const usual = sets.presetsFor(PRESET_DATA, m);
      const old = sets.presetsFor(PRESET_DATA, m, ["Intel(R) UHD Graphics 630", "NVIDIA GeForce GTX 1080 Ti"]);
      assert.strictEqual(old[0].id, "older-gpu", m);
      assert.deepStrictEqual(old.slice(1).map((p) => [p.id, p.settings]), usual.map((p) => [p.id, p.settings]), m + ": the others stay");
      for (const p of old) {
        assert.ok(en[p.name] && fr[p.name] && en[p.key + ".description"], m + ": " + p.name + " translated");
        const s = applyPreset(BASE, p);
        assert.strictEqual(sets.matchPreset(old, (k) => getPath(s, k)), p.id, m + ": " + p.id);
      }
      assert.deepStrictEqual(sets.presetsFor(PRESET_DATA, m, ["AMD Radeon(TM) Graphics", "NVIDIA GeForce RTX 4070 Laptop GPU"]), usual, m);
    }
    assert.ok(sets.olderGpu(["Radeon RX 580 Series"]) && sets.olderGpu(["AMD Radeon RX Vega 64"]));
    for (const n of [undefined, [], ["Intel(R) UHD Graphics"], ["NVIDIA GeForce RTX 2070"], ["AMD Radeon RX 5700 XT"], ["NVIDIA GeForce GTX 1060", "NVIDIA GeForce RTX 5090"]])
      assert.ok(!sets.olderGpu(n), String(n));
  }],
  ["Quest presets follow each model", () => {
    const by = (m) => Object.fromEntries(sets.presetsFor(PRESET_DATA, m).map((p) => [p.base, p.settings]));
    assert.deepStrictEqual(sets.presetsFor(PRESET_DATA, "pico4pro").map((p) => p.id), PRESET_DATA.presets.map((p) => p.id));
    assert.deepStrictEqual(sets.presetsFor(PRESET_DATA, "unknown").map((p) => p.id), PRESET_DATA.presets.map((p) => p.id));
    const q2 = by("quest2"), qp = by("questpro"), q3 = by("quest3"), q3s = by("quest3s");
    // Only the Quest Pro tracks the eyes: it adds the foveated encoder to the compressed edges.
    assert.ok(q2.balanced["game.edgeCompression"] && !q2.balanced["game.foveated"]);
    assert.ok(qp.balanced["game.foveated"] && qp.balanced["game.edgeCompression"]);
    assert.ok(q3.light["game.edgeCompression"] && !q3.light["game.foveated"]);
    // Sizes sent per eye, as described.
    const px = (s) => sent(RESOLUTIONS[s["game.resolution"]].width, s);
    assert.deepStrictEqual([q2.sharpest, q2.balanced, q2.light].map(px), [1920, 1616, 1312]);
    assert.deepStrictEqual([q3.sharpest, q3.balanced, q3.light].map(px), [2208, 1856, 1472]);
    assert.deepStrictEqual([q3s.sharpest, q3s.balanced, q3s.light].map(px), [1920, 1616, 1280]);
    const pico = by("pico4pro");
    assert.deepStrictEqual([pico.sharpest, pico.balanced, pico.light].map(px), [2208, 1888, 1696]);
    // The Quest 3S renders at 1920 px with its own bitrate key; the Quest 3's is removed.
    assert.strictEqual(q3s.sharpest["game.bitrate.sd"], 200);
    assert.ok(!("game.bitrate.hd" in q3s.sharpest));
  }],
  ["French has every English key", () => {
    // During development only en and fr are kept complete; the other languages catch up before a release.
    assert.deepStrictEqual(missingKeys(loadLocales()).fr, [], "fr is missing keys");
    assert.ok(["en", "fr"].every((l) => l in loadLocales()), "en and fr must exist");
  }],
  ["picks the language from the OS locale, English otherwise", () => {
    const av = ["en", "fr", "de", "es", "it", "pt-BR", "ru", "ja", "ko", "zh-CN"];
    assert.strictEqual(pickLanguage("fr-FR", av), "fr");
    assert.strictEqual(pickLanguage("ja-JP", av), "ja");
    assert.strictEqual(pickLanguage("zh-Hans-CN", av), "zh-CN");
    assert.strictEqual(pickLanguage("zh_TW", av), "zh-CN");
    assert.strictEqual(pickLanguage("de-DE", av), "de");
    assert.strictEqual(pickLanguage("pt_PT", av), "pt-BR");
    assert.strictEqual(pickLanguage("pt-BR", av), "pt-BR");
    assert.strictEqual(pickLanguage("ko-KR", av), "ko");
    assert.strictEqual(pickLanguage("nl-NL", av), "en");
    assert.strictEqual(pickLanguage("", av), "en");
  }],
  ["translates with English fallback and placeholders", () => {
    const loc = { en: { a: "Hello {name}", b: "B" }, fr: { a: "Bonjour {name}" } };
    const t = translator(loc, "fr");
    assert.strictEqual(t("a", { name: "Ryu" }), "Bonjour Ryu");
    assert.strictEqual(t("b"), "B");
    assert.strictEqual(t("missing.key"), "missing.key");
  }],
];
