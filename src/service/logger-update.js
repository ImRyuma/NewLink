"use strict";
// Updates the VR Performance Logger shipped with NewLink (folder "logger" next to NewLink.exe) from its own GitHub
// releases, only when the user asks: the VRPL tab looks for a release, then installs it.
const crypto = require("crypto");
const fs = require("fs");
const path = require("path");
const { execFile } = require("child_process");
const { checkForUpdate } = require("../update/update");

const REPOSITORY = "ImRyuma/VRPL";
const EXE = "VRPerformanceLogger.exe";
const MAX_BYTES = 50 * 1024 * 1024;
// What makes it NewLink's logger: the same three settings as in tools/build-app.ps1.
const SETTINGS = { streamer: "newlink", adb_wifi: "false", managed_by: "NewLink" };

/** Version of the logger, "2.4.0", read from the program's version resource; null when it cannot be read. */
function versionOf(exe) {
  let data;
  try { data = fs.readFileSync(exe); } catch (_) { return null; }
  const key = Buffer.from("FileVersion\0", "utf16le"), at = data.indexOf(key);
  if (at < 0) return null;
  const m = /^\0*(\d+\.\d+\.\d+)/.exec(data.toString("utf16le", at + key.length, at + key.length + 64));
  return m ? m[1] : null;
}

/** config.ini with NewLink's settings in it. */
function withSettings(text) {
  for (const [k, v] of Object.entries(SETTINGS)) {
    const line = k + " = " + v, there = new RegExp("^" + k + "[ \\t]*=.*$", "m");
    text = there.test(text) ? text.replace(there, line) : text.trimEnd() + "\r\n\r\n# Set by NewLink.\r\n" + line + "\r\n";
  }
  return text;
}

/** The latest release against the installed version: checkForUpdate's answer, with the archive to install. */
async function check({ current, fetch }) {
  const r = await checkForUpdate({ current, repository: REPOSITORY, fetch });
  if (r.status !== "available") return r;
  const name = "VRPerformanceLogger-" + r.latest.version + "-portable.zip";
  const asset = r.latest.assets.find((a) => a.name === name);
  const sha256 = asset && (/^sha256:([0-9a-f]{64})$/i.exec(asset.digest || "") || [])[1];
  // Nothing to check the download against: not installed.
  if (!sha256) return { status: "error", current, error: "no-archive" };
  const url = "https://github.com/" + REPOSITORY + "/releases/download/v" + r.latest.version + "/" + name;
  return Object.assign(r, { archive: { url, sha256: sha256.toLowerCase() } });
}

async function download({ url, sha256 }, doFetch) {
  const res = await doFetch(url, { headers: { "User-Agent": "NewLink-update-check" }, signal: AbortSignal.timeout(60000) });
  if (!res.ok) throw new Error("download: http " + res.status);
  if (Number(res.headers.get("content-length")) > MAX_BYTES) throw new Error("download: too large");
  const data = Buffer.from(await res.arrayBuffer());
  if (crypto.createHash("sha256").update(data).digest("hex") !== sha256) throw new Error("download: not the published file");
  return data;
}

// Windows' own tar (Windows 10 1803 and later) reads zip archives.
const unzip = (zip, dir) => new Promise((resolve, reject) =>
  execFile(path.join(process.env.SystemRoot || "C:\\Windows", "System32", "tar.exe"), ["-xf", zip, "-C", dir],
    { windowsHide: true, timeout: 60000 }, (e) => (e ? reject(e) : resolve())));

/** A folder is held for a moment by a program that just ended, or by an antivirus. */
async function rename(from, to, tries = 10) {
  for (let i = 1; ; i++) {
    try { return fs.renameSync(from, to); }
    catch (e) {
      if (i >= tries || !["EBUSY", "EPERM", "EACCES"].includes(e.code)) throw e;
      await new Promise((r) => setTimeout(r, 300));
    }
  }
}

/**
 * Installs a release over dir. The logger is only stopped once the new one is ready beside it, and the old one comes
 * back if the exchange fails. stop() ends the programs running from dir. Throws when nothing changed.
 */
async function install({ dir, version, archive, stop, fetch: doFetch = fetch }) {
  const fresh = dir + ".new", old = dir + ".old", zip = dir + ".zip";
  const clean = () => { for (const p of [fresh, old, zip]) fs.rmSync(p, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 }); };
  clean();
  try {
    const data = await download(archive, doFetch);
    fs.writeFileSync(zip, data);
    fs.mkdirSync(fresh);
    await unzip(zip, fresh);
    if (versionOf(path.join(fresh, EXE)) !== version) throw new Error("the archive does not hold version " + version);
    fs.rmSync(path.join(fresh, "install.ps1"), { force: true });   // for an install without NewLink
    const ini = path.join(fresh, "config.ini");
    fs.writeFileSync(ini, withSettings(fs.readFileSync(ini, "utf8")));
    await stop();
    await rename(dir, old);
    try { await rename(fresh, dir); }
    catch (e) { await rename(old, dir); throw e; }
  } finally {
    // Never with the logger's own folder missing: the old one is then the only copy.
    if (fs.existsSync(dir)) try { clean(); } catch (_) { /* cleaned by the next update */ }
  }
}

module.exports = { REPOSITORY, versionOf, withSettings, check, install, rename };
