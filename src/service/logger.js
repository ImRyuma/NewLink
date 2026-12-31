"use strict";
// VR Performance Logger, shipped with NewLink (folder "logger" next to NewLink.exe). When the user turns recording on,
// NewLink starts it and stops it when NewLink quits; the logger itself waits for SteamVR and records each session.
// A logger installed on its own (%LOCALAPPDATA%\Programs\VRPerformanceLogger) is used when present and never stopped
// by NewLink, since NewLink did not start it.
const fs = require("fs");
const path = require("path");
const { spawn, execFile } = require("child_process");
const { rename } = require("./logger-update");

const STOP_SCRIPT = "try { $e = [System.Threading.EventWaitHandle]::OpenExisting('Local\\VRPerformanceLogger.Stop'); [void]$e.Set(); $e.Dispose() } catch { }";

// What the logger collects. Kept in its own user.ini (line "collect = full"), which its window changes too: NewLink
// keeps no copy, and writes it only when the user picks a mode here.
const COLLECT_MODES = ["essential", "standard", "full", "custom"];
const COLLECT_SINCE = "2.5.0";   // an older logger ignores the line
const COLLECT_LINE = /^[ \t]*collect[ \t]*=.*$/gim;

class LoggerControl {
  /** @param {object} o {appDir: folder of NewLink.exe, localAppData, isRunning: async () => boolean} */
  constructor(o) {
    this.appDir = o.appDir;
    this.localAppData = o.localAppData || process.env.LOCALAPPDATA || "";
    this.isRunning = o.isRunning;
    this.started = false;
  }

  bundledExe() { return path.join(this.appDir, "logger", "VRPerformanceLogger.exe"); }
  standaloneExe() { return path.join(this.localAppData, "Programs", "VRPerformanceLogger", "VRPerformanceLogger.exe"); }
  /** The logger to run: NewLink's own copy, else a separate install. */
  exe() { return [this.bundledExe(), this.standaloneExe()].find((p) => fs.existsSync(p)) || null; }

  /** The logger's default data folder (sessions, its log, and the options file NewLink writes). */
  dataDir() { return path.join(this.localAppData, "VRPerformanceLogger"); }

  /** The recorded sessions: one folder per day (yyyy-MM-dd), each holding one folder per session (HH-mm-ss). */
  sessionsDir() { return path.join(this.dataDir(), "sessions"); }

  /**
   * The sessions in a sessions folder, oldest first: [{id: "yyyyMMdd_HHmmss", dir}]. Also reads the layout of older
   * logger versions (sessions\yyyyMMdd_HHmmss), which the logger moves into day folders when it starts.
   */
  static listSessions(root) {
    const list = [];
    const dirs = (d) => { try { return fs.readdirSync(d, { withFileTypes: true }).filter((e) => e.isDirectory()).map((e) => e.name); } catch (_) { return []; } };
    for (const name of dirs(root)) {
      const day = /^(\d{4})-(\d{2})-(\d{2})$/.exec(name);
      if (day) {
        for (const t of dirs(path.join(root, name))) {
          const m = /^(\d{2})-(\d{2})-(\d{2})$/.exec(t);
          if (m) list.push({ id: day[1] + day[2] + day[3] + "_" + m[1] + m[2] + m[3], dir: path.join(root, name, t) });
        }
      } else if (/^\d{8}_\d{6}$/.test(name)) list.push({ id: name, dir: path.join(root, name) });
    }
    return list.sort((a, b) => (a.id < b.id ? -1 : a.id > b.id ? 1 : 0));
  }

  /** Seconds covered by one metrics row, 1 to 30 (1 when missing or invalid). */
  static sampleSec(v) {
    const n = Math.round(Number(v));
    return Number.isFinite(n) ? Math.min(30, Math.max(1, n)) : 1;
  }

  /**
   * Writes the options NewLink controls to settings.ini in the data folder. A running logger reads it within 10 s,
   * so a change applies without restarting it (and without cutting the session being recorded).
   */
  writeOptions(o) {
    const sec = LoggerControl.sampleSec(o && o.sampleSec);
    const file = path.join(this.dataDir(), "settings.ini");
    const text = "# Written by NewLink: options for the VR Performance Logger. Changes apply within 10 seconds.\n"
      + "# Seconds covered by one row of metrics.csv (1 to 30).\nsample_sec = " + sec + "\n";
    try { if (fs.readFileSync(file, "utf8") === text) return { ok: true, sampleSec: sec, unchanged: true }; } catch (_) { /* first write */ }
    fs.mkdirSync(this.dataDir(), { recursive: true });
    fs.writeFileSync(file, text);
    return { ok: true, sampleSec: sec };
  }

  userFile() { return path.join(this.dataDir(), "user.ini"); }

  /** The mode in user.ini; "full", the logger's default, when it is missing or unknown. */
  collectMode() {
    let text = "";
    try { text = fs.readFileSync(this.userFile(), "utf8"); } catch (_) { /* never written */ }
    const line = (text.match(COLLECT_LINE) || []).pop() || "";   // the logger keeps the last one too
    const mode = line.slice(line.indexOf("=") + 1).replace(/ #.*/, "").trim().toLowerCase();
    return COLLECT_MODES.includes(mode) ? mode : "full";
  }

  /** Changes that line alone, in one step: the running logger follows it, and its other settings stay as they are. */
  async setCollectMode(mode) {
    if (!COLLECT_MODES.includes(mode)) throw new Error("unknown mode: " + mode);
    const file = this.userFile(), tmp = file + ".newlink.tmp", line = "collect = " + mode;
    let text = "";
    try { text = fs.readFileSync(file, "utf8").replace(/^\uFEFF/, ""); }
    catch (e) { if (e.code !== "ENOENT") throw e; }   // not read: writing would lose the other settings
    if (text.match(COLLECT_LINE)) text = text.replace(COLLECT_LINE, line);
    else text += (text && !text.endsWith("\n") ? "\r\n" : "") + line + "\r\n";
    fs.mkdirSync(this.dataDir(), { recursive: true });
    fs.writeFileSync(tmp, text);
    await rename(tmp, file);
  }

  /**
   * Calls onChange when user.ini was replaced, by the logger's window for one. The folder is watched, not the file: a
   * replaced file is another one. The logger's journal is written there too, and is passed over.
   */
  watchUserFile(onChange) {
    if (this.watcher) return;
    let timer = null;
    try {
      this.watcher = fs.watch(this.dataDir(), { persistent: false }, (_event, name) => {
        if (String(name).toLowerCase() !== "user.ini") return;
        clearTimeout(timer);
        timer = setTimeout(onChange, 100);   // several events for one change
      });
      this.watcher.on("error", () => { this.watcher.close(); this.watcher = null; });   // the folder is gone
    } catch (_) { this.watcher = null; }
  }

  /** Where NewLink leaves the headset's live values for the logger (it reads them once a second). */
  liveFile() { return path.join(this.dataDir(), "live", "newlink-headset.json"); }

  /**
   * The NewLink headset app's telemetry (headset-control.js, decodeTelemetry), written for the logger so it records
   * the headset's battery, temperature, Wi-Fi and stream on every brand without adb. Replaced in one step (write, then
   * rename) so the logger never reads half a file; the logger ignores it once it is a few seconds old.
   */
  writeHeadsetTelemetry(telemetry, model, now = Date.now()) {
    const file = this.liveFile(), tmp = file + ".tmp";
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(tmp, JSON.stringify(Object.assign({ t: now, source: "newlink-app", model: model || null }, telemetry)));
    fs.renameSync(tmp, file);
  }

  /** Process id of the logger NewLink started, kept in a file: it outlives a NewLink that crashed or was ended. */
  markerFile() { return path.join(this.dataDir(), "started-by-newlink.txt"); }
  /** True when the logger NewLink started earlier (its marker) still runs. */
  startedEarlier() {
    try {
      const pid = Number(fs.readFileSync(this.markerFile(), "utf8"));
      if (!Number.isInteger(pid) || pid <= 0) return false;
      process.kill(pid, 0);   // throws when no such process
      return true;
    } catch (_) { return false; }
  }

  /**
   * Starts recording unless a logger already runs: one started by the user is left alone, one NewLink started
   * before it crashed or was ended is NewLink's again (it stops with the switch and with NewLink).
   */
  async start() {
    const exe = this.exe();
    if (!exe) return { ok: false, reason: "not-installed" };
    if (await this.isRunning()) {
      if (this.startedEarlier()) this.started = true;
      return { ok: true, already: true };
    }
    const child = spawn(exe, [], { detached: true, stdio: "ignore", windowsHide: true, cwd: path.dirname(exe) });
    child.unref();
    this.started = true;
    try { fs.mkdirSync(this.dataDir(), { recursive: true }); fs.writeFileSync(this.markerFile(), String(child.pid || "")); } catch (_) { /* only the takeover after a crash is lost */ }
    return { ok: true };
  }

  /** Stops the logger only if NewLink started it; it closes the current session first. */
  async stop() {
    // Switched off right after a NewLink that crashed: start() never ran, the marker alone says whose logger it is.
    if (!this.started && !((await this.isRunning()) && this.startedEarlier())) return { ok: true, skipped: true };
    this.started = false;
    try { fs.unlinkSync(this.markerFile()); } catch (_) { /* none */ }
    await new Promise((resolve) => execFile("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", STOP_SCRIPT],
      { windowsHide: true, timeout: 10000 }, () => resolve()));
    return { ok: true };
  }

  /**
   * Before NewLink's copy of the logger is replaced: the one NewLink started closes its session (up to 30 s), then
   * whatever still runs from that folder is ended (its session viewer has no other way out). A separate install is
   * left alone.
   */
  async stopForUpdate() {
    let pid = 0;
    try { pid = Number(fs.readFileSync(this.markerFile(), "utf8")); } catch (_) { /* not started by NewLink */ }
    await this.stop();
    const alive = () => { try { process.kill(pid, 0); return true; } catch (_) { return false; } };
    for (let i = 0; pid > 0 && i < 120 && alive(); i++) await new Promise((r) => setTimeout(r, 250));
    await new Promise((resolve) => execFile("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command",
      "Get-Process VRPerformanceLogger -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $env:NEWLINK_LOGGER } | Stop-Process -Force"],
      { windowsHide: true, timeout: 10000, env: Object.assign({}, process.env, { NEWLINK_LOGGER: this.bundledExe() }) }, () => resolve()));
  }

  /** Opens the session viewer: through the running logger, else as a viewer-only process. */
  async openViewer() {
    const exe = this.exe();
    if (!exe) return { opened: false, reason: "not-installed" };
    const args = (await this.isRunning()) ? ["--open-viewer"] : ["--viewer"];
    spawn(exe, args, { detached: true, stdio: "ignore", windowsHide: true, cwd: path.dirname(exe) }).unref();
    return { opened: true };
  }
}

module.exports = { LoggerControl, COLLECT_SINCE };
