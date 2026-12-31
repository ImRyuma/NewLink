"use strict";
const assert = require("assert");
const { LiveStats, parsePing, fromTelemetry } = require("../src/stats/live");

module.exports = [
  ["reads ping replies in any language", () => {
    assert.strictEqual(parsePing("Réponse de 192.168.0.20 : octets=32 temps=4 ms TTL=64"), 4);
    assert.strictEqual(parsePing("Reply from 192.168.0.20: bytes=32 time<1ms TTL=64"), 1);
    assert.ok(Number.isNaN(parsePing("Délai d'attente de la demande dépassé.")));
  }],
  ["takes the frame rate and bitrate from the headset app's telemetry while it streams", () => {
    assert.deepStrictEqual(fromTelemetry({ streaming: true, fpsShown: 89.8, networkMbps: 101.5 }), { fps: 89.8, bitrateMbps: 101.5 });
    const idle = fromTelemetry({ streaming: false, fpsShown: 72, networkMbps: 0 });
    assert.ok(Number.isNaN(idle.fps) && Number.isNaN(idle.bitrateMbps), "not streaming: no numbers");
    assert.ok(Number.isNaN(fromTelemetry(null).fps));
  }],
  ["starts no program while nobody sees the tiles, and still follows the headset's numbers", async () => {
    let every = 0, started = 0, last = null;
    const live = new LiveStats({ measureMs: () => every, onUpdate: (s) => { last = s; },
      headset: () => ({ address: "192.168.1.20", telemetry: { streaming: true, fpsShown: 90, networkMbps: 100 } }),
      run: async (exe) => { started++; return exe === "ping" ? "TTL=64 =7 ms" : "42"; } });
    await live.tick();
    assert.strictEqual(started, 2);
    every = Infinity;
    await live.tick();
    assert.strictEqual(started, 2, "hidden: nothing more");
    assert.deepStrictEqual(last, { fps: 90, bitrateMbps: 100, latencyMs: 7, gpu: 42 });
    every = 0;
    await live.tick();
    assert.strictEqual(started, 4, "seen again");
  }],
];
