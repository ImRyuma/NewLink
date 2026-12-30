"use strict";
const assert = require("assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { LoggerControl } = require("../src/service/logger");

function sandbox() {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "newlink-logger-"));
  const appDir = path.join(root, "app"), local = path.join(root, "local");
  fs.mkdirSync(appDir, { recursive: true });
  return { appDir, local };
}

module.exports = [
  ["prefers NewLink's own logger, else a separate install", () => {
    const s = sandbox();
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => false });
    assert.strictEqual(l.exe(), null);
    fs.mkdirSync(path.join(s.local, "Programs", "VRPerformanceLogger"), { recursive: true });
    fs.writeFileSync(l.standaloneExe(), "");
    assert.strictEqual(l.exe(), l.standaloneExe());
    fs.mkdirSync(path.join(s.appDir, "logger"), { recursive: true });
    fs.writeFileSync(l.bundledExe(), "");
    assert.strictEqual(l.exe(), l.bundledExe());
  }],
  ["leaves a logger it did not start alone", async () => {
    const s = sandbox();
    fs.mkdirSync(path.join(s.appDir, "logger"), { recursive: true });
    fs.writeFileSync(path.join(s.appDir, "logger", "VRPerformanceLogger.exe"), "");
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => true });
    assert.deepStrictEqual(await l.start(), { ok: true, already: true });
    assert.strictEqual(l.started, false);
    assert.deepStrictEqual(await l.stop(), { ok: true, skipped: true });
  }],
  ["takes back the logger it started before NewLink crashed, not one whose process is gone", async () => {
    const s = sandbox();
    fs.mkdirSync(path.join(s.appDir, "logger"), { recursive: true });
    fs.writeFileSync(path.join(s.appDir, "logger", "VRPerformanceLogger.exe"), "");
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => true });
    fs.mkdirSync(l.dataDir(), { recursive: true });
    fs.writeFileSync(l.markerFile(), "999999999");   // no such process
    await l.start();
    assert.strictEqual(l.started, false);
    fs.writeFileSync(l.markerFile(), String(process.pid));   // a process that runs
    assert.deepStrictEqual(await l.start(), { ok: true, already: true });
    assert.strictEqual(l.started, true);
  }],
  ["writes the sampling interval for the logger, bounded to 1-30 s", () => {
    const s = sandbox();
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => false });
    const file = path.join(l.dataDir(), "settings.ini");
    assert.strictEqual(l.writeOptions({ sampleSec: 5 }).sampleSec, 5);
    assert.match(fs.readFileSync(file, "utf8"), /^sample_sec = 5$/m);
    assert.strictEqual(l.writeOptions({ sampleSec: 5 }).unchanged, true);
    assert.strictEqual(l.writeOptions({ sampleSec: 99 }).sampleSec, 30);
    assert.strictEqual(l.writeOptions({ sampleSec: 0 }).sampleSec, 1);
    assert.strictEqual(l.writeOptions({}).sampleSec, 1);
    assert.strictEqual(LoggerControl.sampleSec("12.4"), 12);
    assert.strictEqual(LoggerControl.sampleSec("abc"), 1);
  }],
  ["leaves the headset's live values for the logger", () => {
    const s = sandbox();
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => false });
    l.writeHeadsetTelemetry({ battery: { percent: 80 }, thermalStatus: 1 }, "PICO 4 Pro HMD", 1234);
    l.writeHeadsetTelemetry({ battery: { percent: 79 }, thermalStatus: 1 }, "PICO 4 Pro HMD", 2345);
    const j = JSON.parse(fs.readFileSync(l.liveFile(), "utf8"));
    assert.deepStrictEqual(j, { t: 2345, source: "newlink-app", model: "PICO 4 Pro HMD", battery: { percent: 79 }, thermalStatus: 1 });
    assert.ok(l.liveFile().startsWith(l.dataDir()));
    assert.ok(!fs.existsSync(l.liveFile() + ".tmp"));
  }],
  ["lists sessions in day folders and in the older one-folder-per-session layout", () => {
    const s = sandbox();
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => false });
    const root = l.sessionsDir();
    assert.strictEqual(root, path.join(l.dataDir(), "sessions"));
    assert.deepStrictEqual(LoggerControl.listSessions(root), []);
    for (const d of ["2026-12-05/14-30-05", "2026-12-05/09-00-00", "2026-12-04/23-59-59", "20261203_100000", "2026-12-05/notes", "other"])
      fs.mkdirSync(path.join(root, d), { recursive: true });
    fs.writeFileSync(path.join(root, "2026-12-06"), "");   // a file, not a day folder
    assert.deepStrictEqual(LoggerControl.listSessions(root), [
      { id: "20261203_100000", dir: path.join(root, "20261203_100000") },
      { id: "20261204_235959", dir: path.join(root, "2026-12-04", "23-59-59") },
      { id: "20261205_090000", dir: path.join(root, "2026-12-05", "09-00-00") },
      { id: "20261205_143005", dir: path.join(root, "2026-12-05", "14-30-05") },
    ]);
  }],
  ["changes only the collected data in the logger's user.ini", async () => {
    const s = sandbox();
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => false });
    const text = () => fs.readFileSync(l.userFile(), "utf8");
    assert.strictEqual(l.collectMode(), "full", "no file");
    await l.setCollectMode("standard");
    assert.strictEqual(text(), "collect = standard\r\n");
    const before = "# Written by the window.\r\nstreamer = auto\r\nsample_sec = 5\r\nlanguage = fr\r\ncollect = custom\r\ncollect_items = cpu, logs\r\n";
    fs.writeFileSync(l.userFile(), "\uFEFF" + before);
    assert.strictEqual(l.collectMode(), "custom");
    await l.setCollectMode("essential");
    assert.strictEqual(text(), before.replace("collect = custom", "collect = essential"));
    fs.writeFileSync(l.userFile(), "language = fr\ncollect_items = cpu");
    assert.strictEqual(l.collectMode(), "full", "no line");
    await l.setCollectMode("custom");
    assert.strictEqual(text(), "language = fr\ncollect_items = cpu\r\ncollect = custom\r\n");
    fs.writeFileSync(l.userFile(), "collect = everything\r\n");
    assert.strictEqual(l.collectMode(), "full", "unknown value");
    await assert.rejects(l.setCollectMode("everything"));
    assert.deepStrictEqual(fs.readdirSync(l.dataDir()), ["user.ini"]);
    l.writeOptions({ sampleSec: 3 });   // what NewLink writes when it starts
    assert.strictEqual(text(), "collect = everything\r\n");
  }],
  ["follows user.ini when the logger's window replaces it, not its journal", async () => {
    const s = sandbox();
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => false });
    fs.mkdirSync(l.dataDir(), { recursive: true });
    const seen = [];
    l.watchUserFile(() => seen.push(l.collectMode()));
    const wait = (ms) => new Promise((r) => setTimeout(r, ms));
    const replace = (mode) => { const tmp = l.userFile() + ".tmp"; fs.writeFileSync(tmp, "collect = " + mode + "\r\n"); fs.renameSync(tmp, l.userFile()); };
    fs.appendFileSync(path.join(l.dataDir(), "logger.log"), "line\n");
    await wait(300);
    assert.deepStrictEqual(seen, []);
    replace("essential");
    await wait(300);
    replace("standard");
    await wait(300);
    l.watcher.close();
    assert.deepStrictEqual(seen, ["essential", "standard"]);
  }],
  ["reports a missing logger", async () => {
    const s = sandbox();
    const l = new LoggerControl({ appDir: s.appDir, localAppData: s.local, isRunning: async () => false });
    assert.strictEqual((await l.start()).reason, "not-installed");
    assert.strictEqual((await l.openViewer()).reason, "not-installed");
  }],
];
