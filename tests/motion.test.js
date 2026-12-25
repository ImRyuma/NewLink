"use strict";
// The headset app's controller velocities on VIVE are C++: stream/tools/motion_test.cpp checks them, once built.
const assert = require("assert");
const fs = require("fs");
const path = require("path");
const { spawnSync } = require("child_process");
const exe = path.join(__dirname, "..", "build", "stream", "motion_test.exe");

module.exports = [
  ["VIVE controllers' velocities follow their motion when the runtime does not predict", () => {
    if (!fs.existsSync(exe)) return "skip: build it with stream/build.ps1 -Targets motion_test";
    const r = spawnSync(exe, { encoding: "utf8", windowsHide: true });
    assert.strictEqual(r.status, 0, r.stdout);
  }],
];
