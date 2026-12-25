"use strict";
// The headset app shipped with this PC app (headset\NewLink.apk, with its version and SHA-256 in NewLink.json, written by
// stream/headset/build.ps1): offered to a paired headset whose app is older (headset-control.js, offerUpdate).
const crypto = require("crypto");
const fs = require("fs");
const path = require("path");

const MAX_APK = 64 << 20;   // nl_control.h, kMaxUpdate

/** {versionCode, versionName, sha256 (Buffer), data (Buffer)}, or null when it is not there or not the one described. */
function loadApk(dir) {
  try {
    const info = JSON.parse(fs.readFileSync(path.join(dir, "NewLink.json"), "utf8"));
    const data = fs.readFileSync(path.join(dir, "NewLink.apk"));
    const sha256 = crypto.createHash("sha256").update(data).digest();
    if (!Number.isInteger(info.versionCode) || !info.versionName || !data.length || data.length > MAX_APK ||
        sha256.toString("hex") !== String(info.sha256).toLowerCase()) return null;
    return { versionCode: info.versionCode, versionName: String(info.versionName), sha256, data };
  } catch (_) { return null; }
}

/** What a headset with these capabilities can be updated to: {installed, available, byHand: its app cannot do it}, or null. */
function updateFor(apk, caps) {
  if (!apk || !caps || caps.appVersionCode >= apk.versionCode) return null;
  return { installed: caps.appVersion, available: apk.versionName, byHand: !caps.features.includes("appUpdate") };
}

module.exports = { loadApk, updateFor };
