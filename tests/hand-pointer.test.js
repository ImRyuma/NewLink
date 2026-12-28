"use strict";
// Hands in the headset app's menus are C++: stream/tools/hand_pointer_test.cpp checks them, once built.
const assert = require("assert");
const fs = require("fs");
const path = require("path");
const { spawnSync } = require("child_process");
const exe = path.join(__dirname, "..", "build", "stream", "hand_pointer_test.exe");

module.exports = [
  ["a bare hand points and pinches in the headset's menus", () => {
    if (!fs.existsSync(exe)) return "skip: build it with stream/build.ps1 -Targets hand_pointer_test";
    const r = spawnSync(exe, { encoding: "utf8", windowsHide: true });
    assert.strictEqual(r.status, 0, r.stdout);
  }],
];
