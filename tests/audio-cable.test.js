"use strict";
const assert = require("assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { pickDisabledCable, CableOnDemand } = require("../src/service/audio-cable");

const IN = "CABLE Input (VB-Audio Virtual Cable)", OUT = "CABLE Output (VB-Audio Virtual Cable)";
const off = [{ kind: "R", guid: "{16}", name: "CABLE In 16ch (VB-Audio Virtual Cable)" }, { kind: "R", guid: "{r}", name: IN },
  { kind: "C", guid: "{c}", name: OUT }, { kind: "C", guid: "{m}", name: "Microphone (USB Audio)" }];
const pick = (o) => pickDisabledCable(Object.assign({ outputs: ["Speakers (USB Audio)"], inputs: [], disabled: off, cable: null }, o));
const target = { ids: ["r", "c"], output: IN };
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
/** A cable switch on a fake Windows: `ran` lists what was asked of it. */
function make(o = {}) {
  const file = o.file || path.join(fs.mkdtempSync(path.join(os.tmpdir(), "nl-cable-")), "cable-on.json");
  const ran = [];
  const c = new CableOnDemand(Object.assign({ file, delayMs: 30, find: async () => target,
    run: async (on, ids) => { ran.push((on ? "on " : "off ") + ids); if (on) assert.ok(fs.existsSync(file), "remembered before it is turned on"); } }, o));
  return { c, ran, file };
}
module.exports = [
  ["the disabled VB-Cable is picked, both sides, only when no other cable works", () => {
    assert.deepStrictEqual(pick(), { ids: ["{0.0.0.00000000}.{r}", "{0.0.1.00000000}.{c}"], output: IN });
    assert.strictEqual(pick({ cable: "Steam Streaming Microphone" }), null);
    assert.strictEqual(pick({ disabled: off.slice(0, 2) }), null, "its other side is unplugged or removed");
    assert.strictEqual(pick({ disabled: [off[3]] }), null, "never another device");
    assert.deepStrictEqual(pick({ outputs: [IN], cable: "VB-Audio Virtual Cable" }), { ids: ["{0.0.1.00000000}.{c}"], output: IN }, "only the disabled side");
    assert.strictEqual(pick({ outputs: [IN], inputs: [OUT], disabled: [], cable: "VB-Audio Virtual Cable" }), null, "the user enabled it");
  }],
  ["on with the headset, off a while after it left, not for a short disconnection", async () => {
    const { c, ran, file } = make();
    await c.sync(false);
    await c.sync(true);
    assert.strictEqual(c.output, IN);
    c.sync(false); await wait(5); await c.sync(true); await wait(50);
    assert.deepStrictEqual(ran, ["on r,c"]);
    c.sync(false); await wait(80); await c.ready;
    assert.deepStrictEqual(ran, ["on r,c", "off r,c"]);
    assert.ok(!fs.existsSync(file) && c.output === "");
    c.sync(false); await wait(50);
    assert.strictEqual(ran.length, 2, "nothing of ours left to turn off");
  }],
  ["a headset that comes back while it is turned off gets it again; one that leaves while it is looked for does not", async () => {
    const { c, ran } = make();
    await c.sync(true);
    c.release(); await Promise.resolve(); await c.sync(true);
    assert.strictEqual(c.output, IN);
    assert.ok(ran.length === 1 || ran.join() === "on r,c,off r,c,on r,c");
    const b = make({ find: async () => { b.c.sync(false); return target; } });
    await b.c.sync(true);
    assert.deepStrictEqual(b.ran, []);
  }],
  ["turned off at the next start after a crash, unless the headset connects", async () => {
    const a = make();
    await a.c.sync(true);
    const b = make({ file: a.file, find: async () => null });
    b.c.sync(false); await wait(80); await b.c.ready;
    assert.deepStrictEqual(b.ran, ["off r,c"]);
    const d = make({ find: async () => null });
    await d.c.sync(true); await d.c.release();
    assert.deepStrictEqual(d.ran, [], "nothing disabled: nothing touched");
  }],
  ["the default devices the cable was come back with it, also in a new run of NewLink", async () => {
    const given = [];
    const run = async (on, ids, defaults) => { if (on) given.push(defaults); return on ? "" : "cable: default 5\n"; };
    const a = make({ run });
    await a.c.sync(true); await a.c.release(); await a.c.sync(true); await a.c.release();
    const b = make({ file: a.file, run });
    assert.ok(!b.c.held, "off: nothing to turn off again");
    await b.c.sync(true);
    assert.deepStrictEqual(given, [0, 5, 5]);
    const crashed = make({ file: a.file, run: async () => "cable: default 0" });
    await crashed.c.release();
    assert.strictEqual(crashed.c.defaults, 5, "turned off before it was given them back");
  }],
  ["Windows refuses: what may have been enabled is undone and said; a failed undo is tried again", async () => {
    let refuse = true;
    const { c, file } = make({ run: async (on) => { if (on || refuse) throw new Error("refused"); } });
    await c.sync(true);
    assert.ok(c.failed && c.output === "" && fs.existsSync(file));
    refuse = false;
    await c.release();
    assert.ok(!c.failed && !fs.existsSync(file));
  }],
];
