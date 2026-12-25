"use strict";
const assert = require("assert");
const { Hotspot } = require("../src/service/hotspot");

const answer = (o) => JSON.stringify(Object.assign({ status: "Success", ours: true, band: 0, idle: true, viaWifi: false, ssid: "PC", password: "secret12" }, o));
module.exports = [
  ["turns Windows' hotspot on, then puts back what Windows had", async () => {
    const ran = [], logs = [];
    const h = new Hotspot({ log: (e) => logs.push(e), run: async (s) => { ran.push(s); return answer(ran.length === 2 ? { ours: false, band: 2, idle: false } : {}); } });
    h.set(true);
    await h.set(true);   // again, as after the PC's sleep: what Windows had first is what counts
    assert.deepStrictEqual(h.status, { state: "on", ssid: "PC", password: "secret12", viaWifi: false });
    await h.set(false);
    assert.strictEqual(h.status, null);
    assert.ok(/StopTetheringAsync/.test(ran[2]) && /-ne 0\)/.test(ran[2]) && /\$T::EnableNoConnectionsTimeout/.test(ran[2]));
    await h.set(false);
    assert.strictEqual(ran.length, 3, "nothing to put back twice");
    assert.ok(!JSON.stringify(logs).includes("secret12"));
  }],
  ["leaves a hotspot the user had on, and tells why it cannot start", async () => {
    const ran = [];
    const h = new Hotspot({ run: async (s) => { ran.push(s); return answer({ ours: false, idle: false }); } });
    await h.set(true); await h.set(false);
    assert.ok(!/StopTetheringAsync/.test(ran[1]));
    for (const [run, state] of [[async () => answer({ status: "WiFiDeviceOff" }), "wifi-off"], [async () => { throw new Error("no"); }, "error"]]) {
      const f = new Hotspot({ run });
      await f.set(true);
      assert.strictEqual(f.status.state, state);
    }
  }],
];
