"use strict";
// Desktop mode's keyboard is C++ on both sides: stream/tools/keyboard_test.cpp checks it, once built.
const assert = require("assert");
const fs = require("fs");
const path = require("path");
const { spawnSync } = require("child_process");
const exe = path.join(__dirname, "..", "build", "stream", "keyboard_test.exe");

module.exports = [
  ["The on-screen keyboard's layouts and the key events the PC makes of them", () => {
    if (!fs.existsSync(exe)) return "skip: build it with stream/build.ps1 -Targets keyboard_test";
    const r = spawnSync(exe, { encoding: "utf8", windowsHide: true });
    assert.strictEqual(r.status, 0, r.stdout);
  }],
];
