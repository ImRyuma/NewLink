"use strict";
const assert = require("assert");
const crypto = require("crypto");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { execFileSync } = require("child_process");
const { versionOf, withSettings, check, install } = require("../src/service/logger-update");

const EXE = "VRPerformanceLogger.exe";
// As in a program's version resource: the key, its padding, then the value.
const program = (v) => Buffer.concat([Buffer.alloc(64, 1), Buffer.from("FileVersion\0\0" + v + "\0", "utf16le"), Buffer.alloc(9)]);

/** An installed 2.4.0 and the published archive of 2.5.0. No network, no logger started. */
function sandbox() {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "newlink-vrpl-")), dir = path.join(root, "logger"), src = path.join(root, "src");
  for (const d of [dir, path.join(src, "viewer")]) fs.mkdirSync(d, { recursive: true });
  fs.writeFileSync(path.join(dir, EXE), program("2.4.0"));
  fs.writeFileSync(path.join(src, EXE), program("2.5.0"));
  fs.writeFileSync(path.join(src, "viewer", "index.html"), "new");
  fs.writeFileSync(path.join(src, "config.ini"), "streamer = auto\r\nping_hz = 4\r\nadb_wifi = true\r\n");
  fs.writeFileSync(path.join(src, "install.ps1"), "");
  const zip = path.join(root, "a.zip");
  execFileSync(path.join(process.env.SystemRoot, "System32", "tar.exe"), ["-a", "-cf", zip, "-C", src, "."]);
  const data = fs.readFileSync(zip);
  fs.unlinkSync(zip);
  return { root, dir, data, sha256: crypto.createHash("sha256").update(data).digest("hex"),
    fetch: async () => ({ ok: true, status: 200, headers: new Map(), arrayBuffer: async () => data }) };
}
const left = (s) => fs.readdirSync(s.root).sort();

module.exports = [
  ["reads the logger's version from the program", () => {
    const s = sandbox();
    assert.strictEqual(versionOf(path.join(s.dir, EXE)), "2.4.0");
    assert.strictEqual(versionOf(path.join(s.dir, "none.exe")), null);
  }],
  ["offers a newer release only with a fingerprint to check it against", async () => {
    const name = "VRPerformanceLogger-2.5.0-portable.zip", hash = "ab".repeat(32);
    const fetch = (digest) => async () => ({ status: 200, ok: true, json: async () => [{ tag_name: "v2.5.0", assets: [{ name, digest }] }] });
    const r = await check({ current: "2.4.0", fetch: fetch("sha256:" + hash) });
    assert.strictEqual(r.status, "available");
    assert.deepStrictEqual(r.archive, { url: "https://github.com/ImRyuma/VRPL/releases/download/v2.5.0/" + name, sha256: hash });
    assert.strictEqual((await check({ current: "2.4.0", fetch: fetch(undefined) })).error, "no-archive");
    assert.strictEqual((await check({ current: "2.5.0", fetch: fetch(undefined) })).status, "up-to-date");
  }],
  ["replaces the logger and keeps NewLink's settings", async () => {
    const s = sandbox();
    let stopped = 0;
    await install({ dir: s.dir, version: "2.5.0", archive: { url: "x", sha256: s.sha256 }, fetch: s.fetch, stop: async () => { stopped++; } });
    assert.strictEqual(stopped, 1);
    assert.strictEqual(versionOf(path.join(s.dir, EXE)), "2.5.0");
    assert.ok(fs.existsSync(path.join(s.dir, "viewer", "index.html")) && !fs.existsSync(path.join(s.dir, "install.ps1")));
    const ini = fs.readFileSync(path.join(s.dir, "config.ini"), "utf8");
    for (const line of ["streamer = newlink", "adb_wifi = false", "managed_by = NewLink", "ping_hz = 4"]) assert.ok(ini.split(/\r?\n/).includes(line), line);
    assert.strictEqual(withSettings(ini), ini, "a second time changes nothing");
    assert.deepStrictEqual(left(s), ["logger", "src"]);
  }],
  ["leaves the logger running and in place when the download is not the published file", async () => {
    const s = sandbox();
    const stop = async () => { throw new Error("must not stop"); };
    await assert.rejects(install({ dir: s.dir, version: "2.5.0", archive: { url: "x", sha256: "0".repeat(64) }, fetch: s.fetch, stop }), /not the published file/);
    await assert.rejects(install({ dir: s.dir, version: "2.6.0", archive: { url: "x", sha256: s.sha256 }, fetch: s.fetch, stop }), /does not hold version/);
    assert.strictEqual(versionOf(path.join(s.dir, EXE)), "2.4.0");
    assert.deepStrictEqual(left(s), ["logger", "src"]);
  }],
  ["puts the old logger back when the exchange fails", async () => {
    const s = sandbox();
    // The new folder vanishes at the last moment.
    const stop = async () => fs.rmSync(s.dir + ".new", { recursive: true });
    await assert.rejects(install({ dir: s.dir, version: "2.5.0", archive: { url: "x", sha256: s.sha256 }, fetch: s.fetch, stop }));
    assert.strictEqual(versionOf(path.join(s.dir, EXE)), "2.4.0");
    assert.deepStrictEqual(left(s), ["logger", "src"]);
  }],
];
