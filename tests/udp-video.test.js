"use strict";
// The video over UDP is C++ on both sides: stream/tools/udp_video_test.cpp checks it on a simulated link, once built.
const assert = require("assert");
const fs = require("fs");
const path = require("path");
const { spawnSync } = require("child_process");
const exe = path.join(__dirname, "..", "build", "stream", "udp_video_test.exe");

module.exports = [
  ["The video over UDP survives losses, stalls and damaged packets", () => {
    if (!fs.existsSync(exe)) return "skip: build it with stream/build.ps1 -Targets udp_video_test";
    const r = spawnSync(exe, { encoding: "utf8", windowsHide: true });
    assert.strictEqual(r.status, 0, r.stdout);
  }],
];
