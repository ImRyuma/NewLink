"use strict";
// The headset panel's steps from button to button are C++: stream/tools/panel_step_test.cpp checks them, once built.
const assert = require("assert");
const fs = require("fs");
const path = require("path");
const { spawnSync } = require("child_process");
const exe = path.join(__dirname, "..", "build", "stream", "panel_step_test.exe");

module.exports = [
  ["thumb swipes move between the headset panel's buttons", () => {
    if (!fs.existsSync(exe)) return "skip: build it with stream/build.ps1 -Targets panel_step_test";
    const r = spawnSync(exe, { encoding: "utf8", windowsHide: true });
    assert.strictEqual(r.status, 0, r.stdout);
  }],
];
