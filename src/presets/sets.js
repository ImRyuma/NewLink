// Streaming presets for one headset model (presets.json). "presets" is the default list (tuned on a PICO 4 Pro, also
// used by unknown headsets); a set in "sets" replaces it for the models it lists. A preset in a set may hold
// "byModel": settings that differ for one of its models (null removes a key). Each returned preset has:
//   id    unique id ("sharpest", "quest-xr2.sharpest"), what the settings are matched against
//   base  the generic preset it stands for ("sharpest", "balanced", "light"), for its translated name
//   name  translation key of its name
//   key   translation key prefix of its description ("preset.sharpest", "preset.quest-xr2.sharpest")
// Works in Node (require) and in the browser (window.NewLinkPresetSets).
(function (root, factory) {
  if (typeof module === "object" && module.exports) module.exports = factory();
  else root.NewLinkPresetSets = factory();
})(typeof self !== "undefined" ? self : this, function () {
  "use strict";

  /** The set listing this model, or null (default presets). */
  function setFor(data, modelId) {
    return ((data && data.sets) || []).find((s) => (s.models || []).includes(modelId)) || null;
  }

  /** Whether the PC's graphics cards (Windows' names) are all of the GTX or Radeon RX 400/500/Vega generation; integrated
   * graphics do not count. */
  function olderGpu(gpuNames) {
    const cards = (gpuNames || []).filter((n) => /\b(GTX|RTX|RX|Arc)\b/i.test(n));
    return cards.length > 0 && cards.every((n) => /\bGTX\b|\bRX ([45]\d\d|Vega)\b/i.test(n));
  }

  /**
   * The presets of a headset model, with its own settings resolved, the recommended one first. With an older graphics
   * card (gpuNames), that is a lighter one, and the sharpest is named as heavy.
   */
  function presetsFor(data, modelId, gpuNames) {
    const set = setFor(data, modelId);
    const list = set ? set.presets : (data && data.presets) || [];
    const older = olderGpu(gpuNames) && data && data.olderGpu;
    const presets = list.map((p) => {
      const settings = Object.assign({}, p.settings);
      const own = (p.byModel || {})[modelId];
      if (own) for (const [k, v] of Object.entries(own)) { if (v === null) delete settings[k]; else settings[k] = v; }
      return {
        id: set ? set.id + "." + p.id : p.id,
        base: p.id,
        name: "preset." + p.id + (older && p.id === "sharpest" ? ".heavy" : ".name"),
        key: set ? "preset." + set.id + "." + p.id : "preset." + p.id,
        settings,
      };
    });
    if (older) {
      const key = "preset." + older.id;
      presets.unshift({ id: older.id, base: older.id, name: key + ".name", key, settings: Object.assign({}, older.settings) });
    }
    return presets;
  }

  /** id of the preset the settings match (get reads a dotted key), or null. */
  function matchPreset(presets, get) {
    const hit = presets.find((p) => Object.entries(p.settings).every(([k, v]) => get(k) === v));
    return hit ? hit.id : null;
  }

  return { setFor, olderGpu, presetsFor, matchPreset };
});
