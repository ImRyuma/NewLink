"use strict";
// Update of the headset app by the PC: src/service/headset-update.js here, the transfer in headset-control.test.js; the
// headset's checks are C++, run by stream/tools/update_test.cpp once built.
const assert = require("assert");
const crypto = require("crypto");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { spawnSync } = require("child_process");
const { loadApk, updateFor } = require(path.join(__dirname, "..", "src", "service", "headset-update.js"));
const exe = path.join(__dirname, "..", "build", "stream", "update_test.exe");

module.exports = [
  ["The APK shipped with the app is used only when it is the one its description was made for", () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "nl-apk-"));
    try {
      assert.strictEqual(loadApk(dir), null);   // an app packaged without it
      const data = Buffer.from("an APK");
      const info = { versionCode: 70, versionName: "0.1.69", sha256: crypto.createHash("sha256").update(data).digest("hex").toUpperCase() };
      const describe = (o) => fs.writeFileSync(path.join(dir, "NewLink.json"), JSON.stringify(Object.assign({}, info, o)));
      fs.writeFileSync(path.join(dir, "NewLink.apk"), data);
      describe({});
      const apk = loadApk(dir);
      assert.deepStrictEqual([apk.versionCode, apk.versionName, apk.data.equals(data)], [70, "0.1.69", true]);
      assert.deepStrictEqual(updateFor(apk, { appVersionCode: 69, appVersion: "0.1.68", features: ["appUpdate"] }), { installed: "0.1.68", available: "0.1.69", byHand: false });
      assert.strictEqual(updateFor(apk, { appVersionCode: 64, appVersion: "0.1.63", features: [] }).byHand, true);
      for (const code of [70, 71]) assert.strictEqual(updateFor(apk, { appVersionCode: code, features: ["appUpdate"] }), null);   // never a downgrade
      assert.strictEqual(updateFor(null, { appVersionCode: 1, features: [] }), null);
      assert.strictEqual(updateFor(apk, null), null);
      describe({ sha256: "00".repeat(32) });
      assert.strictEqual(loadApk(dir), null);
      describe({ versionCode: "70" });
      assert.strictEqual(loadApk(dir), null);
    } finally { fs.rmSync(dir, { recursive: true, force: true }); }
  }],
  ["The headset refuses a forged, older or corrupted update", () => {
    if (!fs.existsSync(exe)) return "skip: build it with stream/build.ps1 -Targets update_test";
    const r = spawnSync(exe, { encoding: "utf8", windowsHide: true, cwd: os.tmpdir() });
    assert.strictEqual(r.status, 0, r.stdout);
  }],
];
