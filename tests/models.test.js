"use strict";
const assert = require("assert");
const { identify, bestName } = require("../src/device/models");

module.exports = [
  ["recognises each PICO 4 model from the name it reports", () => {
    const cases = {
      "PICO 4": ["pico4", "dark", false], "PICO 4 Pro": ["pico4pro", "gold", true], "PICO 4 Enterprise": ["pico4enterprise", "gold", true],
      "PICO 4 Ultra": ["pico4ultra", "dark", false], "PICO 4 Ultra Enterprise": ["pico4ultra_enterprise", "white", false],
      "PICO Neo3": ["neo3", "white", false], "Pico Neo 3 Pro Eye": ["neo3proeye", "white", false],
    };
    for (const [name, [id, front, face]] of Object.entries(cases)) {
      const m = identify(name);
      assert.deepStrictEqual([m.id, m.front, m.faceTracking], [id, front, face], name);
    }
  }],
  ["recognises Meta and HTC headsets from their OpenXR system names", () => {
    const cases = {
      "Oculus Quest2": "quest2", "Meta Quest 3": "quest3", "Meta Quest 3S": "quest3s", "Meta Quest Pro": "questpro",
      "VIVE Focus 3": "vivefocus3", "VIVE XR Series": "vivexrelite", "VIVE XR Elite": "vivexrelite",
      "VIVE Focus Vision": "vivefocusvision", "Oculus Quest": "quest1", "Samsung Galaxy XR": "galaxyxr",
      "Apple Vision Pro": "visionpro",
    };
    for (const [name, id] of Object.entries(cases)) assert.strictEqual(identify(name).id, id, name);
    assert.ok(identify("Meta Quest Pro").faceTracking && !identify("Meta Quest 3").faceTracking);
    // A future numbered Quest must not be taken for the first one.
    assert.strictEqual(identify("Meta Quest 4").id, "unknown");
  }],
  ["offers VIVE Ultimate Trackers on VIVE and unknown headsets only", () => {
    for (const n of ["VIVE XR Series", "VIVE Focus 3", "VIVE Focus Vision", "Some new headset"]) assert.ok(identify(n).viveTrackers, n);
    for (const n of ["PICO 4 Pro", "Meta Quest 3"]) assert.ok(!identify(n).viveTrackers, n);
    assert.ok(!identify("VIVE XR Series").motionTrackers, "no PICO card on a VIVE");
  }],
  ["gives every model a drawing", () => {
    const { MODELS } = require("../src/device/models");
    for (const m of MODELS) assert.ok(typeof m.art === "string" && m.art && m.front, m.id);
    assert.strictEqual(identify("PICO Swan").art, "generic");
  }],
  ["names a VIVE by its model when its runtime reports a code name", () => {
    assert.strictEqual(bestName("WAVE:EYA", "VIVE XR Series"), "VIVE XR Series");
    assert.strictEqual(identify(bestName("WAVE:EYA", "VIVE XR Series")).id, "vivexrelite");
    assert.strictEqual(bestName("PICO 4 Pro HMD", "A8110"), "PICO 4 Pro HMD");
    assert.strictEqual(bestName("PICO Swan", "X1"), "PICO Swan");   // none known: the runtime's name
    assert.strictEqual(bestName(undefined, "", "Quest"), "Quest");
  }],
  ["keeps every option for an unknown headset", () => {
    const m = identify("PICO Swan");
    assert.strictEqual(m.id, "unknown");
    assert.strictEqual(m.name, "PICO Swan");
    assert.ok(m.faceTracking && m.motionTrackers);
  }],
];
