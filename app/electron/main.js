"use strict";
// NewLink, Electron main process: window, settings, diagnostics, update check, NewLink's SteamVR driver (installed and
// configured here, engine.js) and the control channel of NewLink's headset app (headset-control.js).
const { app, BrowserWindow, ipcMain, protocol, net, shell, dialog, nativeImage, powerMonitor, Tray, Menu } = require("electron");
const os = require("os");
const path = require("path");
const fs = require("fs");
const { execFile, spawn } = require("child_process");
const { pathToFileURL } = require("url");

const ROOT = path.join(__dirname, "..", "..");              // resources/app (same layout as the repository)
const APP_INFO = JSON.parse(fs.readFileSync(path.join(ROOT, "app", "app.json"), "utf8"));
const { checkForUpdate, compareVersions } = require(path.join(ROOT, "src", "update", "update.js"));
const { identify, bestName } = require(path.join(ROOT, "src", "device", "models.js"));
const vrcft = require(path.join(ROOT, "src", "service", "vrcft.js"));
const vrcftView = () => vrcft.status({ root: ROOT, appData: app.getPath("appData") });
const { startSteamVR, startSteamVRUnattended, waitForSteamVR, steamThinksSteamVRRuns, steamGameRunning, shutdownSteam, vrStartup, regValue } = require(path.join(ROOT, "src", "service", "steamvr.js"));
const library = require(path.join(ROOT, "src", "service", "library.js"));
const diagnostics = require(path.join(ROOT, "src", "service", "diagnostics.js"));
const steamvrLaunchMode = () => (settings.steamvr && settings.steamvr.launchMode === "direct" ? "direct" : "steam");
/**
 * Starts SteamVR the way the settings say (src/service/steamvr.js). Through Steam, a Steam that still believes SteamVR
 * runs would ignore the request: say so ("steam-stuck") so the page can restart Steam (opts.restartSteam), by itself
 * when settings.steamvr.autoRestartSteam is on and no Steam game would be closed (gameRunning).
 */
async function launchSteamVRNow(opts = {}) {
  // NewLink's driver turned off in SteamVR's add-ons (to use another streaming app): SteamVR would start without it.
  const driver = readDriverState();
  if (driver && driver !== "on") { sessionLog({ kind: "steamvr-start", skipped: "driver-" + driver }); return { ok: false, reason: "driver-" + driver }; }
  const mode = steamvrLaunchMode();
  if (mode === "steam") {
    if (opts.restartSteam) {
      const r = await shutdownSteam({ isRunning: async () => (await processes()).has("steam.exe") });
      sessionLog(Object.assign({ kind: "steam-restart" }, r));
      if (!r.ok) return { ok: false, reason: r.reason };
    } else {
      // Steam can take a moment to clear its flag after SteamVR closes: only a lasting flag means it is stuck.
      let stuck = steamThinksSteamVRRuns();
      for (let i = 0; stuck && i < 6; i++) { await new Promise((r) => setTimeout(r, 500)); stuck = steamThinksSteamVRRuns(); }
      if (stuck) {
        const gameRunning = steamGameRunning();
        sessionLog({ kind: "steam-stuck", gameRunning });
        return { ok: false, reason: "steam-stuck", gameRunning };
      }
    }
  }
  // Steam or a SteamVR that did not shut down cleanly can rewrite SteamVR's driver list: the engine (its driver and
  // settings) is applied again right before every start, so SteamVR always finds it.
  if (!service.steamvrRunning) syncEngine({ forceNext: true });
  const via = startSteamVR({ mode, openLink: (u) => shell.openExternal(u) });
  sessionLog({ kind: "steamvr-start", via });
  return { ok: true, via };
}
const { applyEngine, readDriverState, removeOldFingersDriver, NEWLINK_KEYS, LIVE_DRIVER_KEYS, streamRate, newlinkStreamSettings, newlinkAudioSettings, newlinkTrackingSettings, readHeadsetAudio,
  setStreamStopped, writeStreamLive, writeDriverSettings, writeSession, readDriverActive, requestSteamVRQuit, parseKeyValues, driverSettingsFile } =
  require(path.join(ROOT, "src", "service", "engine.js"));
const ENGINE_DRIVER = path.join(ROOT, "steamvr", "newlink");
// Desktop mode of the NewLink headset app: stream/desktop/desktop.cpp, started when the headset asks for it.
const DESKTOP_EXE = path.join(ROOT, "desktop", "newlink_desktop.exe");
// NewLink's own OpenXR runtime (stream/runtime), for the Library's games; its server is newlink_desktop --runtime.
const RUNTIME_JSON = path.join(ROOT, "desktop", "openxr", "newlink-openxr.json");
// Performance analysis of this PC (src/service/performance.js): the analyzer, and where its result is kept.
const performance = require(path.join(ROOT, "src", "service", "performance.js"));
const ANALYZER_EXE = path.join(ROOT, "analyzer", "newlink_analyzer.exe");
let analysisRunning = false;
const { HeadsetControl, loadPcId } = require(path.join(ROOT, "src", "service", "headset-control.js"));
const { RemoteLink, sharedAddress, REMOTE_PORT } = require(path.join(ROOT, "src", "service", "remote-link.js"));
const firewall = require(path.join(ROOT, "src", "service", "firewall.js"));
const { loadApk, updateFor } = require(path.join(ROOT, "src", "service", "headset-update.js"));
let headsetApk;   // the headset app shipped with this one, read when a headset first connects; null without it
const shippedApk = () => (headsetApk === undefined ? (headsetApk = loadApk(path.join(ROOT, "headset"))) : headsetApk);
const { Hotspot, PREFIX: HOTSPOT_PREFIX } = require(path.join(ROOT, "src", "service", "hotspot.js"));
const { pickDisabledCable, CableOnDemand } = require(path.join(ROOT, "src", "service", "audio-cable.js"));
const { PairingStore } = require(path.join(ROOT, "src", "service", "headset-pairing.js"));
const { LiveStats } = require(path.join(ROOT, "src", "stats", "live.js"));
const live = new LiveStats({ onUpdate: (s) => sendToWindow("newlink:stats", s),
  headset: () => (service.appHeadset ? { address: service.appHeadset.address, telemetry: appTelemetry() } : null) });
const { LoggerControl, COLLECT_SINCE } = require(path.join(ROOT, "src", "service", "logger.js"));
const loggerUpdate = require(path.join(ROOT, "src", "service", "logger-update.js"));
const logger = new LoggerControl({ appDir: path.dirname(process.execPath), isRunning: async () => loggerProcessIn(await processes()) });
// "VR Session Logger" was the logger's previous name: a separate install of it may still run.
function loggerProcessIn(p) { return p.has("vrperformancelogger.exe") || p.has("vrsessionlogger.exe"); }
/** Starts or stops the VR Performance Logger to match the "record my sessions" option. */
let loggerUpdating = false;
async function syncLogger() {
  if (loggerUpdating) return { ok: true };   // done once it is updated
  try {
    // Written before a start, so a logger NewLink starts reads it at once; a running one picks it up within 10 s.
    try { logger.writeOptions({ sampleSec: settings.logger && settings.logger.sampleSec }); }
    catch (e) { sessionLog({ kind: "error", where: "logger.writeOptions", message: String(e) }); }
    logger.watchUserFile(() => sendToWindow("newlink:logger", loggerState()));   // its folder exists from here on
    const r = await (settings.logger && settings.logger.enabled ? logger.start() : logger.stop());
    setTimeout(() => superviseService().catch(() => {}), 1500);   // refresh the running state shown on the page
    return r;
  } catch (e) { return { ok: false, reason: e.message }; }
}
const { RESOLUTIONS } = require(path.join(ROOT, "src", "config", "resolutions.js"));
const { readJsonFile, writeJsonFile } = require(path.join(ROOT, "src", "config", "store.js"));
const profiles = require(path.join(ROOT, "src", "config", "profiles.js"));
const presetSets = require(path.join(ROOT, "src", "presets", "sets.js"));
const guide = require(path.join(ROOT, "src", "config", "guide.js"));

app.setName(APP_INFO.name);
app.setPath("userData", path.join(app.getPath("appData"), "NewLink"));
const SETTINGS_FILE = path.join(app.getPath("userData"), "settings.json");

protocol.registerSchemesAsPrivileged([{ scheme: "newlink", privileges: { standard: true, secure: true, supportFetchAPI: true } }]);

// ------------------------------------------------------------------ settings (NewLink's own file)
const DEFAULT_EXTRA = {
  bodyPoints: { waist: true, chest: true, hips: false, knees: true, ankles: true, shoulders: false, elbows: false, wrists: false },
};
function readJson(file) { return readJsonFile(file).value; }
// settings.json holds the global settings and one profile per registered headset (src/config/profiles.js);
// `settings` is the flat view of the global settings and the active profile, `profileFile` the whole file.
let profileFile = null;
let activeProfile = profiles.DEFAULT_PROFILE;
// Profile shown and edited in the window: the active one, or another headset's, edited without touching the session.
let viewedProfile = profiles.DEFAULT_PROFILE;
function loadSettings() {
  const own = readJsonFile(SETTINGS_FILE);
  // An unreadable file is kept aside (never silently replaced) and the problem goes to session.log.
  if (own.status === "unreadable") sessionLog({ kind: "error", where: "loadSettings", message: own.error, keptAs: own.keptAs || null });
  if (profiles.isProfileFile(own.value)) profileFile = profiles.normalize(own.value);
  else {
    // Schema 1 (or first start): the current settings become the default profile, which the first headset to connect
    // starts from. The old file is kept as settings.schema1.json, which an older NewLink can be pointed back to.
    if (own.value) try { fs.copyFileSync(SETTINGS_FILE, SETTINGS_FILE.replace(/.json$/, ".schema1.json"), fs.constants.COPYFILE_EXCL); } catch (_) { /* already kept */ }
    profileFile = profiles.normalize(profiles.migrate(own.value || {}));
    sessionLog({ kind: "settings-migrated", schema: profiles.SCHEMA, profile: profileFile.global.lastUsedDeviceId });
  }
  activeProfile = viewedProfile = profileFile.global.lastUsedDeviceId;
  // A fresh install (no settings.json yet) opens the getting-started guide once (src/config/guide.js).
  return guide.markFirstStart(withDefaults(profiles.view(profileFile, activeProfile)), own.status);
}
/** Fills the groups NewLink needs (a new profile or an older file may lack them). */
function withDefaults(s) {
  for (const [k, v] of Object.entries(DEFAULT_EXTRA)) if (!s[k]) s[k] = JSON.parse(JSON.stringify(v));
  s.general = Object.assign({}, s.general || {});
  s.steamvr = Object.assign({ launchMode: "steam", autoRestartSteam: false }, s.steamvr || {});
  s.logger = Object.assign({ enabled: false, sampleSec: 1 }, s.logger || {});
  s.logger.sampleSec = LoggerControl.sampleSec(s.logger.sampleSec);
  // Headset microphone: found by itself (a virtual audio cable) unless picked by hand. Older versions also kept an
  // engine and headset app choice here, gone with the only one left.
  s.engine = Object.assign({ micAuto: true, micDevice: "" }, s.engine || {});
  s.library = library.normalize(s.library);
  delete s.engine.mode;
  delete s.engine.headsetApp;
  // Face tracking: older versions had a "send the face" switch next to the mode; the mode's Off does it now.
  if (s.lab && "faceTrackingSend" in s.lab) {
    s.lab = Object.assign({}, s.lab);
    if (s.lab.faceTrackingSend === false) s.lab.faceTrackingMode = 0;
    delete s.lab.faceTrackingSend;
  }
  return s;
}
let settings;
/** Writes settings.json; `keys` (names only, never values) go to session.log so a lost change can be traced. */
function saveSettings(keys) {
  fs.mkdirSync(path.dirname(SETTINGS_FILE), { recursive: true });
  profiles.split(profileFile, settings, activeProfile);
  const r = writeJsonFile(SETTINGS_FILE, profileFile);
  if (keys || r.fallback || r.attempts > 1) sessionLog({ kind: "settings-saved", keys: keys || null, attempts: r.attempts, fallback: r.fallback });
}
/**
 * A headset connected: its profile becomes the active one (created from the current settings when the headset is new)
 * and the last used. Returns true when the settings changed, then sent to the window, the session and the engine.
 */
const presetPending = new Set();   // profiles created before their headset's model was known (this run)
function useHeadsetProfile(rawKey, name, via) {
  if (!rawKey || !profileFile) return false;
  const key = profiles.resolve(profileFile, rawKey);   // a merged identifier stands for the entry it was merged into
  const known = !!profileFile.profiles[key];
  const entry = profileFile.headsets[key];
  if (key === activeProfile && known && entry && (entry.modelId !== "unknown" || identify(name).id === "unknown") &&
    (!via || (entry.via || []).includes(via))) return false;
  profiles.split(profileFile, settings, activeProfile);
  // A new headset of a known model starts from its model's recommended streaming preset (the first one).
  const modelId = identify(name).id;
  const recommended = modelId !== "unknown" ? presetSets.presetsFor(readJson(path.join(ROOT, "presets.json")), modelId, service.gpus)[0] : null;
  const r = profiles.ensureProfile(profileFile, key, { from: activeProfile, modelId, reportedName: name || undefined,
    via: via ? [via] : undefined, preset: recommended ? recommended.settings : undefined });
  // A PICO greets with its Android model ("A8110"), unknown here, and names itself in its capabilities right after:
  // the profile made at the greeting gets its model's preset then.
  if (r.created && !recommended) presetPending.add(key);
  const late = !r.created && !!recommended && presetPending.delete(key);
  if (late) for (const [k, v] of Object.entries(recommended.settings)) setPath(profileFile.profiles[key], k, v);
  const switched = key !== activeProfile || late;
  const followed = viewedProfile === activeProfile;   // the window showed the active profile: it follows the new one
  activeProfile = key;
  if (followed) viewedProfile = key;
  profileFile.global.lastUsedDeviceId = key;
  settings = withDefaults(profiles.view(profileFile, activeProfile));
  try { saveSettings(); } catch (e) { sessionLog({ kind: "error", where: "saveSettings", message: String(e) }); }
  sessionLog({ kind: "profile", profile: key, created: r.created, switched });
  sendToWindow("newlink:profiles", profilesView());
  if (!switched) return false;
  if (followed) sendToWindow("newlink:settings", viewedSettings());
  syncEngine();
  return true;
}
/** Profile of the headset connected right now (NewLink's headset app), or null. */
function connectedProfile() {
  return service.appHeadset ? activeProfile : null;
}
/** Flat settings of the profile shown in the window. */
function viewedSettings() {
  return viewedProfile === activeProfile ? settings : withDefaults(profiles.view(profileFile, viewedProfile));
}
/** Registered headsets and which profile is active, shown, connected and last used, for the window. */
function profilesView() {
  const f = profileFile || { headsets: {}, profiles: {}, global: {} };
  return {
    active: activeProfile, viewed: viewedProfile, connected: connectedProfile(), lastUsed: f.global.lastUsedDeviceId,
    hasDefault: !!f.profiles[profiles.DEFAULT_PROFILE],
    headsets: profiles.listHeadsets(f).map((h) => ({ id: h.id, modelId: h.modelId, reportedName: h.reportedName, customName: h.customName,
      addedAt: h.addedAt, via: h.via || [], capabilities: h.capabilities || null, capabilitiesAt: h.capabilitiesAt || null,
      pairedSince: (pairedOf(h.id)[0] || {}).since || null })),
  };
}
/** The headsets paired with this PC (src/service/headset-pairing.js), created with the control channel's PC id. */
let pairingStore = null;
function pairing() {
  if (!pairingStore) pairingStore = new PairingStore({ file: path.join(app.getPath("appData"), "NewLink", "pairing.txt"), pcId: loadPcId() });
  return pairingStore;
}
/** Pairing entries whose headset has this profile (the profile key is derived from the headset app's id). */
function pairedOf(profileId) {
  if (!profileFile) return [];
  return pairing().list().filter((e) => profiles.resolve(profileFile, profiles.deviceKey("newlink-app:" + e.id)) === profileId);
}
/** Forgets the pairing of a profile's headset and closes its connection: it must show a code again. */
function unpairProfile(profileId) {
  const gone = pairedOf(profileId);
  for (const e of gone) {
    pairing().remove(e.id);
    if (control) control.disconnect(e.id);
  }
  if (gone.length) sessionLog({ kind: "headset-unpaired", profile: profileId });
  return gone.length > 0;
}
/** What the running NewLink driver and desktop streamer apply live (engine.js writeStreamLive keeps LIVE_DRIVER_KEYS). */
function engineLiveValues() {
  return driverValues();
}
/**
 * Installs NewLink's SteamVR driver and writes its settings. SteamVR rewrites its settings when it exits, so this waits
 * until SteamVR is closed (service.enginePending).
 */
// forceNext: NewLink starts SteamVR right after (engine.js, forceNextStart).
// The driver's settings: resolution, bitrate, codec, super resolution and colours from the streaming and video tabs, the
// volumes from the audio tab, face and body tracking from the tracking tab (NEWLINK_KEYS).
function driverValues() {
  const e = settings.engine || {};
  const caps = (service.appHeadset && service.appHeadset.capabilities) || ((profileFile && profileFile.headsets[activeProfile]) || {}).capabilities;
  const v = Object.assign({ refreshRate: streamRate(e.refreshRate, caps && caps.refreshRates) },
    newlinkStreamSettings(settings.game, RESOLUTIONS), newlinkAudioSettings(settings.audio), newlinkTrackingSettings(settings), {
      // Headset microphone: "" lets the driver find a virtual audio cable, otherwise the device picked by hand.
      // VB-Cable turned on by NewLink is named, so that a SteamVR already running starts playing into it.
      micDevice: e.micAuto === false ? (e.micDevice || "off") : cable && !isVbCable((settings.audio || {}).source) ? cable.output : "",
    });
  // Over the Internet, the home connection's upload is the limit, not the Wi-Fi the bitrate was set for (per eye).
  if (overInternet()) v.bitrateKbps = Math.min(v.bitrateKbps, remoteMbps() * 500);
  return v;
}
const overInternet = () => !!service.appHeadset && service.appHeadset.link === "internet";
const remoteMbps = () => Math.min(100, Math.max(10, Number((settings.remote || {}).mbps) || 30));
function syncEngine({ forceNext = false, settingsOnly = false } = {}) {
  // The driver's settings live in NewLink's own file: written at once, SteamVR running or not (the next start reads them).
  const settingsMoved = writeDriverSettings(driverValues());
  if (!settingsMoved) sessionLog({ kind: "error", where: "writeDriverSettings" });
  // Registering the driver touches SteamVR's own files, which it rewrites when it exits: that waits until it is closed.
  if (service.steamvrRunning) { service.enginePending = true; return { ok: false, reason: "steamvr-running" }; }
  // A changed setting: the driver's own file is enough. Its installation (500 files compared) is done at NewLink's
  // start and before every SteamVR start.
  if (settingsOnly && !service.enginePending) return { ok: settingsMoved };
  service.enginePending = false;
  try {
    const r = applyEngine(true, { source: ENGINE_DRIVER, forceNext, settingsMoved });
    sessionLog(Object.assign({ kind: "engine" }, r));
    return r;
  } catch (err) { return { ok: false, reason: err.message }; }
}
/** VB-Cable is picked by hand, as the PC sound sent or for the microphone: wanted even when another virtual cable works. */
const isVbCable = (name) => String(name || "").includes("VB-Audio Virtual Cable");
const vbCableByHand = () => { const e = settings.engine || {}; return isVbCable((settings.audio || {}).source) || (e.micAuto === false && isVbCable(e.micDevice)); };
/** VB-Cable kept disabled in Windows, on while a headset is connected (src/service/audio-cable.js), unless turned off. */
let cable = null;
let keepCable = false;   // NewLink closes and the stream goes on, or NewLink opens again: the cable stays on
function syncCable() {
  if (!cable) cable = new CableOnDemand({ file: path.join(app.getPath("userData"), "cable-on.json"), log: sessionLog,
    find: async () => { await readAudioDevices(); return disabledCable; },
    run: (on, ids, defaults) => new Promise((resolve, reject) => execFile(DESKTOP_EXE,
      ["--cable-default", String(defaults), on ? "--cable-on" : "--cable-off", ids.join(",")],
      { windowsHide: true, timeout: 10000 }, (e, out) => (e ? reject(new Error(String(out).trim() || e.message)) : resolve(String(out))))),
    onChange: () => {
      audioCache.at = 0;
      writeDriverSettings(driverValues());
      writeStreamLive(engineLiveValues());
    } });
  const e = settings.engine || {};
  return cable.sync(!!service.appHeadset && e.cableOnDemand !== false && (e.micAuto !== false || vbCableByHand()));
}
/**
 * Control channel for the NewLink headset app (src/service/headset-control.js): announces this PC so the headset's
 * panel can list it, reconnect to it and start SteamVR.
 */
let control = null;
// The Wi-Fi this PC makes for the headset (Settings > General), on while NewLink runs.
const hotspot = new Hotspot({ log: (e) => sessionLog(e), onChange: () => sendToWindow("newlink:headset", headsetView()) });
const hotspotWanted = () => !!(settings.hotspot || {}).enabled;
let remote = null;   // RemoteLink while remote access is on (Settings > General)
/** A headset that is not paired asks to pair: the window asks for the code the headset shows. */
function onPairing(p) {
  const asked = !!service.pairing;
  service.pairing = p.state === "paired" || p.state === "ended" ? null : p;
  sendToWindow("newlink:pairing", { request: service.pairing, state: p.state, name: p.name });
  if (p.state === "paired") sendToWindow("newlink:profiles", profilesView());
  // Hidden in the notification area, nothing would tell the user that a code is asked.
  if (service.pairing && !asked && service.win && !service.win.isDestroyed() && !service.win.isVisible()) showWindow();
}
/** Remote access follows its setting; `again`: its address changed. */
function syncRemote(again = false) {
  const r = settings.remote || {};
  // A connection shared by Windows (ICS) with the headset behind another router: only the headset can reach the PC.
  const lan = !r.enabled && !hotspotWanted() ? sharedAddress() : null;
  if (remote && (!(r.enabled || lan) || again || remote.o.lan !== lan)) { remote.stop(!r.enabled && !remote.o.lan); remote = null; }
  if ((r.enabled || lan) && !remote && control) {
    remote = new RemoteLink({ lan, pairing: pairing(), control, host: String(r.host || "").trim(), name: os.hostname(), log: sessionLog, onPairing,
      certFile: path.join(app.getPath("appData"), "NewLink", "remote-cert.json"),
      onChange: () => sendToWindow("newlink:headset", headsetView()) });
    remote.start().catch((e) => sessionLog({ kind: "error", where: "remoteLink", message: String(e && e.message) }));
  }
}

/**
 * Starts the desktop streamer for the headset at `address` (one at a time). It captures the screen chosen last,
 * sends it with the PC's sound and moves the mouse where the headset points; it ends when the headset leaves desktop
 * mode, and with NewLink. While SteamVR runs, its driver lets go of the headset meanwhile (the stop flag it watches,
 * engine.js setStreamStopped) and takes it back when the desktop ends.
 */
let desktopProc = null, desktopKind = null;   // kind: "desktop", or "library" (the OpenXR runtime server)
let desktopSize = "", desktopAddress = null;  // the runtime server's picture arguments; the headset it streams to
/** The Library's render settings: its own (headset > Library > Settings), else the streaming tab's. */
function libraryRender() {
  const v = driverValues();
  return library.renderSettings(settings.library, { eyeSize: v.eyeSize, mbps: Math.round(v.bitrateKbps * 2 / 1000) });
}
/** The headset microphone's output, both kinds: left out for the first virtual audio cable, "off", or the audio tab's pick. */
function micArgs() {
  const mic = driverValues().micDevice;
  return mic ? ["--mic", mic] : [];
}
/** The runtime server's picture arguments (its bitrate is per eye). */
function runtimeArgs() {
  const r = libraryRender();
  const d = driverValues();
  // The streaming tab's refresh rate, as in SteamVR mode (a Quest starts at 72 Hz), when the headset offers it.
  const caps = service.appHeadset && service.appHeadset.capabilities;
  const fps = library.runtimeFps(d.refreshRate, caps && caps.refreshRates);
  // The streaming tab's edge compression, as in SteamVR mode, at the Library's own resolution.
  const encode = d.encodeSize ? ["--encode-size", String(Math.round(r.eyeSize * d.encodeSize / d.eyeSize)),
    "--warp-edge", String(d.warpEdgePercent)] : [];
  return ["--eye-size", String(r.eyeSize), "--bitrate", String(overInternet() ? Math.min(r.mbps, remoteMbps()) * 500 : r.mbps * 500)].concat(encode, r.audio ? [] : ["--audio", "off"],
    micArgs(), fps ? ["--fps", String(fps)] : [], d.udpVideo ? ["--udp", "1"] : []);
}
const runtimeSize = () => runtimeArgs().join(" ");
/** Ends the streamer if one runs; resolves once it is gone. */
function stopDesktop() {
  const p = desktopProc;
  if (!p || p === true) return Promise.resolve();
  p.stopping = true;   // ended on purpose: not started again (runDesktop)
  return new Promise((resolve) => { p.once("exit", () => resolve()); p.kill(); setTimeout(resolve, 3000); });
}
async function startDesktop(address, kind = "desktop") {
  if (!address || !fs.existsSync(DESKTOP_EXE) || (kind === "library" && !hasRuntime())) return "unsupported";
  if (cable) await cable.ready;   // the streamer looks for the microphone's output once, when it starts
  // The runtime server takes the streaming tab's resolution and bitrate when it starts: started again when they
  // changed since (unless a game runs on it).
  if (desktopProc && desktopKind === kind && (kind !== "library" || gamePid || desktopSize === runtimeSize())) return "alreadyRunning";
  if (desktopProc === true) return "failed";   // the other one is starting
  await stopDesktop();   // the stream goes to one of them at a time
  const pauseDriver = !!service.steamvrRunning;
  if (pauseDriver) setStreamStopped(true);
  writeStreamLive(engineLiveValues());   // the headset volume, which the streamer reads
  desktopProc = true;   // taken while the driver lets go
  desktopKind = kind;
  // The headset opens its stream connection when it gets the answer: by then the driver, which checks its stop flag
  // twice a second, must have let go of it, or it would connect first.
  return new Promise((resolve) => setTimeout(() => { runDesktop(address, pauseDriver, kind); resolve("started"); },
    pauseDriver ? 900 : 0));
}
function runDesktop(address, pauseDriver, kind) {
  const e = settings.engine;
  if (kind === "library") { desktopSize = runtimeSize(); desktopAddress = address; }
  const args = kind === "library" ? ["--runtime", "1", "--host", address, "--parent", String(process.pid), ...runtimeArgs()]
    : ["--host", address, "--screen", String(Number(e.desktopScreen) || 0), "--parent", String(process.pid), ...micArgs()];
  let p;
  try { p = spawn(DESKTOP_EXE, args, { windowsHide: true, stdio: ["ignore", "pipe", "pipe"] }); }
  catch (err) {
    desktopProc = null;
    if (pauseDriver) setStreamStopped(false);
    sessionLog({ kind: "error", where: "desktop", message: String(err && err.message) });
    return;
  }
  desktopProc = p;
  sessionLog({ kind: "desktop", event: "started" });
  let rest = "";
  const onData = (d) => {
    rest += d.toString();
    const lines = rest.split(/\r?\n/);
    rest = lines.pop();
    for (const line of lines) {
      if (!line) continue;
      sessionLog({ kind: kind === "library" ? "runtime" : "desktop", message: line });
      // The game that runs on the runtime (started from the Library or by hand): the headset can close it.
      const g = /^runtime: game (connected \(pid (\d+)\)|left)/.exec(line);
      if (g) { gamePid = g[2] ? Number(g[2]) : null; if (control) control.pushStatus(); }
      // Remembers the screen shown, for next time ("desktop: screen 2 of 3, ...").
      const m = /^desktop: screen (\d+) of \d+/.exec(line);
      if (m && Number(m[1]) - 1 !== Number(e.desktopScreen || 0)) {
        e.desktopScreen = Number(m[1]) - 1;
        try { saveSettings(["engine.desktopScreen"]); } catch (_) { /* kept in memory */ }
      }
    }
  };
  p.stdout.on("data", onData);
  p.stderr.on("data", onData);
  // A streamer that could not start ("error", no "exit" follows) gives the headset back like one that ended.
  let over = false;
  const ended = (code) => {
    if (over) return;
    over = true;
    if (desktopProc === p) { desktopProc = null; desktopKind = null; }
    if (kind === "library") gamePid = null;
    if (pauseDriver) setStreamStopped(false);
    sessionLog({ kind: "desktop", event: "ended", code });
    // The runtime server stopped by itself (a crash): started again, since the headset's Library waits for it and
    // games come and go meanwhile. Once only, if it falls again within a minute.
    if (kind === "library" && !p.stopping && !desktopProc && Date.now() - (runDesktop.lastRestart || 0) > 60000) {
      runDesktop.lastRestart = Date.now();
      sessionLog({ kind: "runtime-restart", reason: "ended", code });
      setTimeout(() => { if (!desktopProc) startDesktop(address, "library"); }, 2000);
    }
  };
  p.on("error", (err) => { sessionLog({ kind: "error", where: "desktop", message: String(err && err.message) }); ended(null); });
  p.on("exit", ended);
}

// ------------------------------------------------------------------ Library (src/service/library.js)
let gamePid = null;            // the game on NewLink's runtime, from the runtime server's log
let libraryScan = null;
// The runtime is bundled only by build-app.ps1 -OpenXR: without it the Library is off (no scan, nothing in the headset).
const hasRuntime = () => fs.existsSync(RUNTIME_JSON);
// The games found by the last scan (Steam, scanned folders), kept in settings.library.found.
const libraryList = () => library.buildList(settings.library, settings.library.found || []);
const libraryShown = () => libraryList().filter((g) => !g.hidden);
// Covers made small once (the headset shows them 128 px wide): a JPEG Buffer by source file, null when unreadable.
const coverCache = new Map();
function smallCover(file) {
  if (!file) return null;
  if (!coverCache.has(file)) {
    const img = nativeImage.createFromPath(file);
    coverCache.set(file, img.isEmpty() ? null : img.resize({ width: 200, quality: "good" }).toJPEG(80));
  }
  return coverCache.get(file);
}
function libraryView() {
  const games = libraryList().map((g) => {
    const c = smallCover(g.cover);
    return Object.assign({}, g, { cover: c ? "data:image/jpeg;base64," + c.toString("base64") : null });
  });
  return { games, folders: settings.library.folders.slice(), scanning: !!libraryScan, runtime: hasRuntime() };
}
function libraryChanged() {
  const shown = hasRuntime() ? libraryShown() : [];
  if (control) control.setLibrary(shown.map((g) => g.name), shown.map((g) => smallCover(g.cover)), libraryRender());
  sendToWindow("newlink:library", libraryView());
}
/** Scans Steam and the folders again (one scan at a time); the list goes to the headset and the window. */
function scanLibrary() {
  if (libraryScan) return libraryScan;
  const steamDir = regValue("HKCU\\Software\\Valve\\Steam", "SteamPath");
  libraryScan = library.scanAll(settings.library, steamDir)
    .then((found) => {
      settings.library.found = found;
      saveSettings(["library.found"]);
      sessionLog({ kind: "library-scan", found: found.length });
    })
    .catch((e) => sessionLog({ kind: "error", where: "library-scan", message: String(e && e.message) }))
    .finally(() => { libraryScan = null; libraryChanged(); });
  sendToWindow("newlink:library", libraryView());
  return libraryScan;
}
/** Starts the game the headset picked (its index in the list sent); Steam first for a Steam game. */
async function launchLibraryGame(index) {
  const game = libraryShown()[index];
  if (!game || !fs.existsSync(game.exe) || !fs.existsSync(RUNTIME_JSON)) return "failed";
  if (gamePid) return "alreadyRunning";
  // A Steam game checks that Steam runs (with the app id it is given, it does not start Steam itself).
  // shortcut: Steam's sign-in is not checked, only its process, given 10 s to sign in; ask Steam when that is too short.
  if (game.appid && !(await processes()).has("steam.exe")) {
    const steamExe = regValue("HKCU\\Software\\Valve\\Steam", "SteamExe");
    if (!steamExe) return "failed";
    spawn(steamExe, ["-silent"], { detached: true, stdio: "ignore" }).unref();
    for (let i = 0; i < 60 && !(await processes()).has("steam.exe"); i++) await new Promise((r) => setTimeout(r, 1000));
    await new Promise((r) => setTimeout(r, 10000));
  }
  const p = library.launch(game, RUNTIME_JSON);
  p.on("error", (e) => sessionLog({ kind: "error", where: "library-launch", message: String(e && e.message) }));
  sessionLog({ kind: "library-launch", game: game.name, source: game.source });
  return "started";
}
/** Settings changed in the headset's Library: kept, and the runtime server restarted with them when no game runs. */
let restartTimer = null;
function setLibraryRender(r) {
  settings.library.render = library.renderSettings({ render: r }, libraryRender());
  saveSettings(["library.render"]);
  libraryChanged();
  clearTimeout(restartTimer);
  restartTimer = setTimeout(async () => {   // after the last change: a slider sends several
    if (desktopKind !== "library" || gamePid || desktopSize === runtimeSize() || !desktopAddress) return;
    sessionLog({ kind: "runtime-restart", size: runtimeSize() });
    await startDesktop(desktopAddress, "library");
  }, 1500);
}
function quitLibraryGame() {
  if (!gamePid) return;
  sessionLog({ kind: "library-quit", pid: gamePid });
  execFile("taskkill", ["/pid", String(gamePid), "/t", "/f"], { windowsHide: true }, () => {});
}

let steamvrBackBy = 0;       // SteamVR is being restarted from here: until when it is expected back (ms, 0: it is not)
let steamvrStarting = null;   // the start a headset asked for, until it is over
function syncControl() {
  if (!control) {
    control = new HeadsetControl({
      pcId: loadPcId(), pairing: pairing(), name: os.hostname(), log: sessionLog,
      // "SteamVR runs" for the headset means a SteamVR whose NewLink driver took the headset.
      // Still said during a restart asked here, so that the headset waits for it instead of going back to its home.
      flags: () => ((service.steamvrRunning ? readDriverActive() !== false : Date.now() < steamvrBackBy) ? 1 : 0) | (gamePid ? 4 : 0),
      apk: shippedApk,
      launchGame: launchLibraryGame,
      quitGame: quitLibraryGame,
      librarySettings: setLibraryRender,
      launch: async (target, peer) => {
        if (target === "desktop") return startDesktop(peer && peer.address);
        if (target === "library") return startDesktop(peer && peer.address, "library");
        if (target !== "steamvr") return "unsupported";
        if (desktopKind === "library") await stopDesktop();   // SteamVR's driver takes the stream back
        // A SteamVR started without NewLink (its driver stayed out of it): asked from the headset, it is closed and
        // started again as NewLink's.
        const restart = service.steamvrRunning;
        if (restart && readDriverActive() !== false) return "alreadyRunning";
        // NewLink's driver turned off in SteamVR's add-ons: the window says how to turn it back on.
        const driver = readDriverState();
        if (driver && driver !== "on") {
          sessionLog({ kind: "steamvr-start", via: "headset", skipped: "driver-" + driver });
          sendToWindow("newlink:headset", headsetView());
          return "failed";
        }
        // Asked from the headset, where nobody can be asked: through Steam, checking that SteamVR really starts
        // (src/service/steamvr.js, startSteamVRUnattended). SteamVR's own launcher, offline, is the last resort.
        // Answered at once: closing SteamVR and the checks can take up to a minute when Steam has to restart.
        if (steamvrStarting) return "started";   // asked again while the first start is still under way
        if (restart) sessionLog({ kind: "steamvr-start", via: "headset", restart: "driver-inactive" });
        steamvrStarting = (restart ? stopSteamVR() : Promise.resolve())
          .then(() => startSteamVRUnattended({ mode: steamvrLaunchMode(), openLink: (u) => shell.openExternal(u), log: sessionLog,
            wait: (ms) => waitForSteamVR(ms, { isUp: async () => (await processes()).has("vrserver.exe") }),
            beforeStart: () => { if (!service.steamvrRunning) syncEngine({ forceNext: true }); } }))
          .then((r) => sessionLog(Object.assign({ kind: "steamvr-start" }, r)))
          .catch((e) => sessionLog({ kind: "error", where: "startSteamVRUnattended", message: String(e && e.message) }))
          .finally(() => { steamvrStarting = null; });
        return "started";
      },
    });
    control.on("pairing", onPairing);
    // The NewLink headset app identifies itself by its own random id (kept by the app); its capabilities come
    // right after, once it proved it is paired. Its profile becomes the active one.
    const keyOf = (h) => profiles.deviceKey("newlink-app:" + h.headsetId);
    control.on("headset", (h) => {
      service.appHeadset = h.connected ? { rawKey: keyOf(h), name: h.name, address: h.address || null, link: h.link || (String(h.address).startsWith(HOTSPOT_PREFIX) ? "hotspot" : null), capabilities: null } : null;
      writeSession(service.appHeadset);   // a SteamVR started by hand meanwhile is NewLink's (engine.js writeSession)
      if (h.connected) {
        useHeadsetProfile(keyOf(h), h.name, "app");
        syncEngine({ settingsOnly: true });   // the bitrate depends on the link (driverValues)
        writeStreamLive(engineLiveValues());
      }
      syncCable();
      pushSession();
    });
    control.on("link-mode", (m) => {
      if (service.appHeadset && service.appHeadset.rawKey === keyOf(m)) service.appHeadset.linkMode = m.mode;
      sendToWindow("newlink:headset", headsetView());
    });
    control.on("capabilities", (c) => {
      const caps = c.capabilities;
      if (service.appHeadset && service.appHeadset.rawKey === keyOf(c)) service.appHeadset.capabilities = caps;
      const reported = bestName(caps.system, caps.model, c.name);
      if (service.appHeadset && service.appHeadset.rawKey === keyOf(c)) {
        service.appHeadset.model = reported;
        writeSession(service.appHeadset);   // before SteamVR starts: the driver adds this headset's controllers
      }
      useHeadsetProfile(keyOf(c), reported, "app");
      const key = profiles.resolve(profileFile, keyOf(c));
      // The system name the runtime reports ("PICO 4 Pro HMD") says more than the Android model the app greets with.
      const entry = profileFile.headsets[key];
      const renamed = !!(entry && reported && entry.reportedName !== reported);
      if (renamed) entry.reportedName = reported;
      if (profiles.setCapabilities(profileFile, key, caps) || renamed) {
        try { saveSettings(); } catch (e) { sessionLog({ kind: "error", where: "saveSettings", message: String(e) }); }
      }
      sessionLog({ kind: "headset-capabilities", profile: key, model: caps.model, system: caps.system, runtime: caps.runtime,
        app: caps.appVersion, codecs: caps.codecs, features: caps.features, refreshRates: caps.refreshRates });
      sendToWindow("newlink:headset", headsetView());
      sendToWindow("newlink:profiles", profilesView());
    });
    // Once a second from headset app 0.1.1 on: battery, thermal state, Wi-Fi and the stream as the headset sees it.
    control.on("telemetry", (e) => {
      const h = service.appHeadset;
      if (!h || h.rawKey !== keyOf(e)) return;
      const t = e.telemetry;
      // The window is told only when what it shows changes (stream on or off, battery, charging, heat, Wi-Fi band, signal
      // in 5 dB steps).
      const shown = (x) => x && JSON.stringify([x.streaming, x.battery.percent, x.battery.charging, x.thermalStatus, x.wifi && x.wifi.band,
        x.wifi && x.wifi.rssiDbm !== null ? Math.round(x.wifi.rssiDbm / 5) : null]);
      const changed = shown(h.telemetry) !== shown(t);
      if (!h.telemetry || (t.thermalStatus || 0) !== (h.telemetry.thermalStatus || 0)) {
        sessionLog({ kind: "headset-telemetry", battery: t.battery.percent, charging: t.battery.charging, thermal: t.thermalStatus,
          wifiMhz: t.wifi && t.wifi.mhz, rssi: t.wifi && t.wifi.rssiDbm });
      }
      h.telemetry = t;
      h.telemetryAt = Date.now();
      try {
        const caps = h.capabilities || {};
        if (service.loggerRunning) logger.writeHeadsetTelemetry(t, bestName(caps.system, caps.model, h.name));
      } catch (err) { sessionLog({ kind: "error", where: "writeHeadsetTelemetry", message: String(err) }); }
      if (changed) sendToWindow("newlink:headset", headsetView());
    });
    control.start();
    sessionLog({ kind: "control", running: true });
    // The Library is scanned at NewLink's very first start only; afterwards, when the user asks (Scan again, folders).
    if (!settings.library.found && hasRuntime()) scanLibrary(); else libraryChanged();
  }
}
function setPath(obj, dotted, value) {
  const keys = dotted.split(".");
  let o = obj;
  for (const k of keys.slice(0, -1)) o = o[k] = (o[k] && typeof o[k] === "object") ? o[k] : {};
  o[keys[keys.length - 1]] = value;
}

// ------------------------------------------------------------------ system state (read only)
function run(file, args, timeoutMs = 15000) {
  return new Promise((resolve) => execFile(file, args, { windowsHide: true, timeout: timeoutMs, maxBuffer: 4 << 20 },
    (err, stdout) => resolve(err ? "" : String(stdout))));
}
/**
 * Audio devices for the headset microphone. `outputs`: active Windows output devices, named
 * as the driver names them ("Speakers (Realtek(R) Audio)"), for the manual choice. `cable`: the virtual audio cable
 * the driver picks by itself (FindVirtualCable: Voicemeeter's spare input, Steam Streaming Microphone, VB-Audio
 * Virtual Cable, Virtual Audio Cable), with `mic`, the recording device apps should then choose, and `voicemeeter`
 * when that input must still be routed to a B bus in Voicemeeter. Read from the registry; cached 10 s.
 * `cableDisabled`: VB-Cable is installed but disabled in Windows (0x10000000 in its state), and no other cable works.
 */
const AUDIO_DEVICES_SCRIPT = [
  "[Console]::OutputEncoding = [Text.Encoding]::UTF8",
  "foreach ($kind in 'Render', 'Capture') {",
  "  Get-ChildItem \"HKLM:\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\$kind\" | ForEach-Object {",
  "    $state = (Get-ItemProperty $_.PSPath).DeviceState",
  "    if ($state -in 1, 2, 0x10000001) {",
  "      $off = if ($state -eq 1) { '' } else { 'off|' + $_.PSChildName + '|' }",
  "      $p = Get-ItemProperty (Join-Path $_.PSPath 'Properties')",
  "      $off + $kind.Substring(0, 1) + '|' + $p.'{a45c254e-df1c-4efd-8020-67d146a850e0},2' + ' (' + $p.'{b3f8fa53-0004-438e-9003-51a46e139bfc},6' + ')'",
  "    }",
  "  }",
  "}",
].join("\n");
let audioCache = { at: 0, value: null };
async function audioDevices() {
  if (audioCache.value && Date.now() - audioCache.at < 10000) return audioCache.value;
  if (!audioReading) audioReading = readAudioDevices().finally(() => { audioReading = null; });
  return audioReading;
}
let audioReading = null;
/** Names of this PC's graphics cards, for the streaming presets; read once. */
let gpusReading = null;
function gpuNames() {
  if (!gpusReading) gpusReading = run("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command",
    "[Console]::OutputEncoding = [Text.Encoding]::UTF8; (Get-CimInstance Win32_VideoController).Name"])
    .then((out) => (service.gpus = out.split(/\r?\n/).map((s) => s.trim()).filter(Boolean)));
  return gpusReading;
}
let disabledCable = null;   // pickDisabledCable, from the last reading
async function readAudioDevices() {
  const out = await run("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", AUDIO_DEVICES_SCRIPT]);
  const lines = out.split(/\r?\n/).map((s) => s.trim()).filter(Boolean);
  const list = (k) => lines.filter((l) => l.startsWith(k + "|")).map((l) => l.slice(2));
  const outputs = list("R").sort((a, b) => a.localeCompare(b));
  const inputs = list("C");
  // Voicemeeter's spare virtual input (Banana: AUX, Potato: VAIO3), never its main one (often Windows' default output).
  const vm = outputs.find((n) => /Voicemeeter AUX VAIO/i.test(n)) || outputs.find((n) => /Voicemeeter VAIO3/i.test(n));
  const steam = outputs.some((n) => /Steam Streaming Microphone/i.test(n));   // installed with Steam
  const vb = outputs.some((n) => /VB-Audio Virtual Cable/i.test(n));
  const vac = outputs.find((n) => /Virtual Audio Cable/i.test(n) && !/VB-Audio/i.test(n));
  const value = { outputs, cable: null };
  if (vm) Object.assign(value, { cable: vm.replace(/\s*\(.*\)$/, ""), mic: inputs.find((n) => /^Voicemeeter Out B1\b/i.test(n)) || "Voicemeeter Out B1", voicemeeter: true });
  else if (steam) Object.assign(value, { cable: "Steam Streaming Microphone", mic: inputs.find((n) => /Steam Streaming Microphone/i.test(n)) || "Steam Streaming Microphone" });
  else if (vb) Object.assign(value, { cable: "VB-Audio Virtual Cable", mic: inputs.find((n) => /^CABLE Output.*VB-Audio Virtual Cable/i.test(n)) || "CABLE Output (VB-Audio Virtual Cable)" });
  else if (vac) Object.assign(value, { cable: "Virtual Audio Cable", mic: inputs.find((n) => n === vac) || vac });
  const disabled = lines.filter((l) => l.startsWith("off|")).map((l) => { const [, guid, kind, ...name] = l.split("|"); return { guid, kind, name: name.join("|") }; });
  disabledCable = pickDisabledCable({ outputs, inputs, disabled, cable: vbCableByHand() ? null : value.cable });
  value.cableDisabled = !!disabledCable || !!(cable && cable.held);   // shows the option
  value.cableFailed = !!(cable && cable.failed);
  audioCache = { at: Date.now(), value };
  return value;
}
/** The outputs the NewLink driver sends to the headset right now (StreamServer::WriteAudioSources); [] if none. */
function audioSources() {
  if (!service.steamvrRunning) return [];
  try {
    return fs.readFileSync(path.join(process.env.LOCALAPPDATA || "", "NewLink", "audio-sources.txt"), "utf8")
      .split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
  } catch (_) { return []; }
}
let lastProcesses = new Set();
async function processes() {
  const out = await run("tasklist", ["/FO", "CSV", "/NH"]);
  if (!out.trim()) return lastProcesses;   // failed or timed out: not "SteamVR closed"
  return lastProcesses = new Set(out.split(/\r?\n/).map((l) => (l.split('","')[0] || "").replace(/^"/, "").toLowerCase()).filter(Boolean));
}
/** Name of the headset whose profile is in use, as it last reported itself (shown while it is offline). */
function lastHeadsetName() {
  const e = profileFile && profileFile.headsets[activeProfile];
  return e ? e.customName || e.reportedName || null : null;
}

// ------------------------------------------------------------------ state of the session
const service = { win: null, appHeadset: null };

function sendToWindow(channel, data) { if (service.win && !service.win.isDestroyed()) service.win.webContents.send(channel, data); }

/** NewLink's session log (what happened, errors; never identifiers), kept small: %APPDATA%\NewLink\logs\session.log. */
const SESSION_LOG = path.join(app.getPath("userData"), "logs", "session.log");
function sessionLog(entry) {
  try {
    fs.mkdirSync(path.dirname(SESSION_LOG), { recursive: true });
    if (fs.existsSync(SESSION_LOG) && fs.statSync(SESSION_LOG).size > 2 << 20) fs.renameSync(SESSION_LOG, SESSION_LOG + ".old");
    fs.appendFileSync(SESSION_LOG, new Date().toISOString() + " " + JSON.stringify(entry) + "\n");
  } catch (_) { /* logging must never break the session */ }
}

/** Follows SteamVR and the logger (running or not), applies the driver once SteamVR closes, runs the control channel. */
async function superviseService() {
  const p = await processes();
  const vrWas = service.steamvrRunning;
  service.steamvrRunning = p.has("vrserver.exe");
  if (!vrWas && service.steamvrRunning && steamvrBackBy !== Infinity) steamvrBackBy = 0;   // it is back
  const loggerWas = service.loggerRunning;
  service.loggerRunning = loggerProcessIn(p);
  if (loggerWas !== service.loggerRunning) sendToWindow("newlink:logger", loggerState());
  // SteamVR closed: the logger's last session and counts changed (once it wrote them).
  if (vrWas && !service.steamvrRunning) setTimeout(() => { sendToWindow("newlink:logger", loggerState()); keepSessionLogs(); }, 5000);
  if (service.enginePending && !service.steamvrRunning) syncEngine();
  syncControl();
  syncRemote();
  writeSession(service.appHeadset);   // kept fresh while the headset stays connected
  if (vrWas !== service.steamvrRunning) pushSession();
  followHeadsetAudio();
  // The outputs the driver sends to the headset (audio tab, "sent now"): they appear after NewLink's window opened.
  const capturing = audioSources();
  if (JSON.stringify(capturing) !== JSON.stringify(service.capturing || [])) {
    service.capturing = capturing;
    sendToWindow("newlink:audio-sources", capturing);
  }
}

/**
 * The headset volume and microphone changed in the headset's game menu (the driver writes them, readHeadsetAudio)
 * become the audio tab's settings, so the app and the headset show the same. Read when the file changes.
 */
function followHeadsetAudio() {
  const h = readHeadsetAudio();
  const at = h ? h.at : 0;   // no file yet: the first change made in the headset creates it, and counts
  const first = service.headsetAudioAt === undefined;
  if (at === service.headsetAudioAt) return;
  service.headsetAudioAt = at;
  if (first || !h) return;   // a change from before NewLink started
  const a = settings.audio || (settings.audio = {});
  if (a.headsetVolume === h.volume && (a.micEnabled !== false) === h.mic) return;
  a.headsetVolume = h.volume;
  a.micEnabled = h.mic;
  try { saveSettings(["audio.headsetVolume", "audio.micEnabled"]); } catch (e) { sessionLog({ kind: "error", where: "saveSettings", message: String(e) }); }
  writeDriverSettings(driverValues());   // the next SteamVR start keeps them
  writeStreamLive(engineLiveValues());   // the driver already has them: nothing goes back to the headset
  sessionLog({ kind: "headset-audio", volume: h.volume, mic: h.mic });
  if (viewedProfile === activeProfile) sendToWindow("newlink:settings", viewedSettings());
}

/** The NewLink headset app's last telemetry, while it is fresh (it comes once a second). */
function appTelemetry() {
  const h = service.appHeadset;
  return h && h.telemetry && Date.now() - h.telemetryAt < 5000 ? h.telemetry : null;
}

function headsetView() {
  const h = service.appHeadset;
  const tl = appTelemetry();
  const name = h ? bestName(h.capabilities && h.capabilities.system, h.capabilities && h.capabilities.model, h.name) : lastHeadsetName();
  const streaming = !!(h && service.steamvrRunning && tl && tl.streaming);
  return {
    name, model: identify(name).id, live: !!h, connection: (h && h.link) || null,
    linkMode: (h && h.linkMode) || null,   // the ways to this PC it may use (headset-control.js LINKS); null: not connected or an older app
    hotspot: hotspot.status,   // {state, ssid, password, viaWifi}, null when off
    remote: remote ? remote.status : null,   // remote access: {state, address}, null when off
    // From the NewLink headset app (standard Android APIs, any brand).
    battery: tl ? tl.battery.percent : undefined,
    charging: tl ? !!tl.battery.charging : undefined,
    telemetry: tl,
    steamvr: service.steamvrRunning ? "running" : "stopped", streaming, desktop: !!(h && desktopProc && !streaming),
    // Whether SteamVR loads NewLink's driver ("on", "off" in its add-ons, "safe-mode"; null without SteamVR).
    driver: readDriverState(),
    // Profile in use, and what its headset reported (live from the NewLink headset app, else the last report kept).
    profile: activeProfile,
    appConnected: !!h,
    appUpdate: h && h.capabilities ? updateFor(shippedApk(), h.capabilities) : null,   // {installed, available, byHand}
    capabilities: (h && h.capabilities) || ((profileFile && profileFile.headsets[activeProfile]) || {}).capabilities || null,
  };
}

/** The facts the Diagnostics tab and the report are made from (src/service/diagnostics.js, collect). */
async function diagnosticFacts() {
  const h = service.appHeadset;
  let driverLive = null;
  try { driverLive = JSON.parse(fs.readFileSync(path.join(process.env.LOCALAPPDATA || "", "NewLink", "driver-live.json"), "utf8")); } catch (_) { /* none yet */ }
  let streamSettings = null;
  try { streamSettings = parseKeyValues(fs.readFileSync(driverSettingsFile(), "utf8")); } catch (_) { /* never applied */ }
  let streamLive = null, runtimeLive = null;
  try { streamLive = parseKeyValues(fs.readFileSync(path.join(process.env.LOCALAPPDATA || "", "NewLink", "stream-live.txt"), "utf8")); } catch (_) { /* never streamed */ }
  try { runtimeLive = JSON.parse(fs.readFileSync(path.join(process.env.LOCALAPPDATA || "", "NewLink", "runtime-live.json"), "utf8")); } catch (_) { /* NLXR never ran */ }
  const running = await processes();
  // The headset's capabilities: live from the NewLink headset app, else the last ones its profile kept.
  const caps = (h && h.capabilities) || ((profileFile && profileFile.headsets[activeProfile]) || {}).capabilities || null;
  return diagnostics.collect({
    run, processes: running, streamLive, runtimeLive,
    faceTracking: Object.assign(vrcft.status({ root: ROOT, appData: app.getPath("appData") }), { running: running.has("vrcfacetracking.exe") }),
    steamvr: { installed: !!vrStartup(), running: !!service.steamvrRunning, driver: readDriverState(),
      driverActive: service.steamvrRunning ? readDriverActive() : null },
    driverLive,
    headset: h || caps ? { name: h ? h.name : null, connected: !!h, appVersion: (caps || {}).appVersion || null, telemetry: appTelemetry(),
      capabilities: caps ? { model: caps.model, system: caps.system, runtime: caps.runtime, codecs: caps.codecs, features: caps.features,
        refreshRates: caps.refreshRates } : null } : null,
    streamSettings,
    performance: performance.load(performance.analysisFile(app.getPath("appData"))),
    steamvrInfo: steamvrPaths() ? diagnostics.steamvrInfo(steamvrPaths()) : null,
    crashes: crashDumps(),
  });
}
/** SteamVR's folder and its settings folder, from openvrpaths.vrpath; null when unknown. */
function steamvrPaths() {
  try {
    const vp = JSON.parse(fs.readFileSync(path.join(process.env.LOCALAPPDATA || "", "openvr", "openvrpaths.vrpath"), "utf8"));
    return vp.runtime && vp.runtime[0] && vp.config && vp.config[0] ? { runtime: vp.runtime[0], config: vp.config[0] } : null;
  } catch (_) { return null; }
}
/** NewLink's own crash dumps (Electron's crash reporter): how many, and the last one's date. */
function crashDumps() {
  const found = [];
  const walk = (dir, depth) => {
    let list = [];
    try { list = fs.readdirSync(dir, { withFileTypes: true }); } catch (_) { return; }
    for (const e of list) {
      const p = path.join(dir, e.name);
      if (e.isDirectory() && depth < 3) walk(p, depth + 1);
      else if (e.name.endsWith(".dmp")) { try { found.push(fs.statSync(p).mtime); } catch (_) { /* gone */ } }
    }
  };
  walk(path.join(app.getPath("userData"), "logs", "crash"), 0);
  walk(app.getPath("crashDumps"), 0);
  found.sort((a, b) => b - a);
  return { count: found.length, last: found[0] ? found[0].toISOString() : null };
}
/** SteamVR's vrserver.txt, from the log folder OpenVR lists; null when unknown. */
function steamvrLog() {
  try {
    const vp = JSON.parse(fs.readFileSync(path.join(process.env.LOCALAPPDATA || "", "openvr", "openvrpaths.vrpath"), "utf8"));
    const dir = (vp.log || [])[0];
    return dir ? path.join(dir, "vrserver.txt") : null;
  } catch (_) { return null; }
}

/**
 * Keeps NewLink's last SteamVR session and the headset app's log for a later report: SteamVR overwrites its logs after
 * two starts, and Android's log is short.
 */
const KEPT_SESSION = path.join(app.getPath("userData"), "logs", "last-steamvr-session.log");
const KEPT_HEADSET = path.join(app.getPath("userData"), "logs", "last-headset.log");
async function keepSessionLogs() {
  try {
    const file = steamvrLog();
    const own = file ? diagnostics.lastSession(diagnostics.tail(file, 4 << 20)) : "";
    fs.mkdirSync(path.dirname(KEPT_SESSION), { recursive: true });
    if (own) fs.writeFileSync(KEPT_SESSION, own);
    const headset = control ? await control.headsetLog() : "";
    if (headset) fs.writeFileSync(KEPT_HEADSET, headset);
  } catch (e) { sessionLog({ kind: "error", where: "keepSessionLogs", message: String(e && e.message) }); }
}

/** Closes SteamVR as its own window would (forced after 10 s), which ends the stream. */
async function stopSteamVR() {
  // NewLink's driver closes SteamVR properly (VREvent_DriverRequestedQuit). A SteamVR without it, or one that does not
  // close within 10 s, is closed by its window, then forced: vrserver.exe has no window, so a plain taskkill would not
  // end it while a headset streams.
  const graceful = readDriverActive() === true && requestSteamVRQuit();
  if (!graceful) await run("taskkill", ["/IM", "vrmonitor.exe"]);
  for (let i = 0; i < 40; i++) {
    if (!(await processes()).has("vrserver.exe")) break;
    if (i === 20) {
      if (graceful) await run("taskkill", ["/IM", "vrmonitor.exe"]);
      await run("taskkill", ["/F", "/IM", "vrserver.exe"]);
    }
    await new Promise((r) => setTimeout(r, 500));
  }
  sessionLog({ kind: "steamvr-stop", via: graceful ? "driver" : "taskkill" });
  service.steamvrRunning = false;
}

/** Closes SteamVR and starts it again; the headset must be connected. */
async function restartSteamVR() {
  steamvrBackBy = Infinity;
  let r = null;
  try {
    await stopSteamVR();
    r = await launchSteamVRNow();
  } finally { steamvrBackBy = r && r.ok ? Date.now() + 60000 : 0; }
  return r;
}

function pushSession() {
  sendToWindow("newlink:headset", headsetView());
  sendToWindow("newlink:profiles", profilesView());
  // Home tiles: while the headset app is connected (its telemetry, a ping and the GPU load).
  if (service.appHeadset) live.start();
  else if (live.timer) { live.stop(); sendToWindow("newlink:stats", Object.assign({}, live.stats)); }
}

// ------------------------------------------------------------------ start with Windows
// An entry in Windows' startup apps (HKCU ...\CurrentVersion\Run, value "NewLink"), set from Settings, General or the
// getting-started guide. Windows starts NewLink with --startup: the window opens minimised. The
// uninstaller removes the entry (package\NewLink.iss).
const STARTUP_ARG = "--startup";
const startedAtLogin = process.argv.includes(STARTUP_ARG);
const loginItem = () => ({ path: process.execPath, args: [STARTUP_ARG], name: APP_INFO.name });
function startWithWindows() {
  try {
    const s = app.getLoginItemSettings(loginItem());
    // Turned off in Task Manager's startup apps: the entry stays but Windows does not run it.
    return !!(s.executableWillLaunchAtLogin !== undefined ? s.executableWillLaunchAtLogin : s.openAtLogin);
  } catch (_) { return false; }
}

// ------------------------------------------------------------------ IPC (the only door between the page and the system)
function registerIpc(win) {
  ipcMain.handle("newlink:get-state", async () => ({
    app: { version: APP_INFO.version, startWithWindows: startWithWindows() },
    settings: viewedSettings(), profiles: profilesView(), headset: headsetView(), stats: Object.assign({}, live.stats),
    pairing: service.pairing || null,
    logger: loggerState(), vrcft: vrcftView(), audio: Object.assign({ capturing: audioSources() }, await audioDevices()),
    gpus: await gpuNames(),
  }));
  ipcMain.handle("newlink:start-with-windows", async (_e, on) => {
    try { app.setLoginItemSettings(Object.assign(loginItem(), { openAtLogin: !!on, enabled: !!on })); }
    catch (e) { sessionLog({ kind: "error", where: "start-with-windows", message: String(e) }); }
    const enabled = startWithWindows();
    sessionLog({ kind: "start-with-windows", wanted: !!on, enabled });
    return { ok: enabled === !!on, enabled };
  });
  // NewLink's VRCFaceTracking module: copied into VRCFaceTracking's module folder on request.
  ipcMain.handle("newlink:install-vrcft", async () => {
    const r = vrcft.install({ root: ROOT, appData: app.getPath("appData") });
    sessionLog({ kind: "vrcft-install", ok: r.ok, reason: r.reason });
    return Object.assign(r, { vrcft: vrcftView() });
  });
  ipcMain.handle("newlink:set-settings", async (_e, changes) => {
    if (!changes || typeof changes !== "object") return { applied: false, saved: false };
    const before = driverValues();   // what the running driver has: only what changes may need a SteamVR restart
    // Another headset's profile is shown: its own settings change in the file only, the session keeps the active ones.
    const elsewhere = viewedProfile !== activeProfile;
    const forActive = {};
    for (const [k, v] of Object.entries(changes)) {
      if (!/^[A-Za-z0-9_.]+$/.test(k) || k.split(".").some((p) => p === "__proto__" || p === "constructor" || p === "prototype")) continue;
      if (elsewhere && profiles.PROFILE_KEYS.includes(k.split(".")[0])) setPath(profileFile.profiles[viewedProfile], k, v);
      else { setPath(settings, k, v); forActive[k] = v; }
    }
    try { saveSettings(Object.keys(changes)); } catch (e) { sessionLog({ kind: "error", where: "saveSettings", message: String(e) }); throw e; }
    if (elsewhere) {
      if (!Object.keys(forActive).length) return { applied: false, saved: true, reason: "other-profile" };
      changes = forActive;
    }
    if ("logger.sampleSec" in changes) settings.logger.sampleSec = LoggerControl.sampleSec(settings.logger.sampleSec);
    if ("logger.enabled" in changes || "logger.sampleSec" in changes) {
      await syncLogger();
      if (Object.keys(changes).every((k) => k.startsWith("logger."))) return { applied: true, saved: true };   // nothing for the headset
    }
    if ("general.tray" in changes) updateTray();
    if ("hotspot.enabled" in changes) hotspot.set(hotspotWanted());
    if ("remote.enabled" in changes || "remote.host" in changes) syncRemote("remote.host" in changes);
    // The NewLink driver reads its settings when SteamVR starts.
    const forEngine = (k) => k.startsWith("engine.") || k === "remote.mbps" || NEWLINK_KEYS.some((n) => k === n || k.startsWith(n + "."));
    if (!Object.keys(changes).some(forEngine)) return { applied: true, saved: true };   // used by this app only
    syncCable();
    const r = syncEngine({ settingsOnly: true });
    // The volumes also reach a desktop streamer that runs without SteamVR.
    writeStreamLive(engineLiveValues());
    superviseService().catch(() => {});
    // SteamVR is running: the driver values that changed and that it applies live (colours, sharpening, bitrate, encoded
    // size, volumes...: LIVE_DRIVER_KEYS) apply now through its live file, the others at its restart (restartFor: e.g.
    // eyeSize, the render resolution). A value set again unchanged (a preset's resolution) needs nothing.
    if (r.reason === "steamvr-running") {
      const after = driverValues();
      const restartFor = Object.keys(after).filter((k) => !LIVE_DRIVER_KEYS.includes(k) && k !== "audioDevice" &&
        JSON.stringify(after[k]) !== JSON.stringify(before[k]));
      return restartFor.length ? { applied: false, saved: true, savedRestartSteamVR: true, restartFor } : { applied: true, saved: true };
    }
    return { applied: r.ok, saved: true, reason: r.ok ? undefined : r.reason };
  });
  // Headset profiles (src/config/profiles.js): which one the window shows, the user's names, merging and forgetting.
  const profilesReply = () => ({ profiles: profilesView(), settings: viewedSettings() });
  ipcMain.handle("newlink:title-bar", (_e, symbolColor) => {
    if (typeof symbolColor === "string" && /^#[0-9a-f]{6}$/i.test(symbolColor))
      try { win.setTitleBarOverlay({ color: "#00000000", symbolColor, height: 36 }); } catch (_) { /* not supported */ }
  });
  // The icon's menu in the page's language: the page has the translations.
  ipcMain.handle("newlink:tray-texts", (_e, a) => {
    if (!a || typeof a.open !== "string" || typeof a.quit !== "string") return;
    trayTexts = { open: a.open, quit: a.quit };
    updateTray();
  });
  ipcMain.handle("newlink:set-link-mode", (_e, mode) => !!control && control.setLinkMode(mode));
  ipcMain.handle("newlink:view-profile", (_e, id) => {
    if (typeof id === "string" && profileFile.profiles[id]) viewedProfile = id;
    return profilesReply();
  });
  ipcMain.handle("newlink:rename-headset", (_e, a) => {
    const name = profiles.rename(profileFile, a && a.id, a && a.name);
    saveSettings(["headsets.customName"]);
    sessionLog({ kind: "headset-renamed", profile: a.id });
    return Object.assign(profilesReply(), { name });
  });
  ipcMain.handle("newlink:move-headset", (_e, a) => {
    profiles.move(profileFile, a && a.id, a && a.by);
    saveSettings(["headsets.order"]);
    return profilesReply();
  });
  ipcMain.handle("newlink:merge-headsets", async (_e, a) => {
    const from = a && a.from, into = a && a.into;
    profiles.split(profileFile, settings, activeProfile);
    profiles.merge(profileFile, from, into);
    const switched = activeProfile === from;
    if (switched) activeProfile = into;
    if (viewedProfile === from) viewedProfile = into;
    settings = withDefaults(profiles.view(profileFile, activeProfile));
    saveSettings(["headsets.merge"]);
    sessionLog({ kind: "headsets-merged", from, into });
    // The profile in use was merged into another: its kept settings now apply, as when another headset connects.
    if (switched) syncEngine();
    return profilesReply();
  });
  ipcMain.handle("newlink:allow-firewall", async () => ({ ok: await firewall.allow(process.execPath, REMOTE_PORT) }));
  // The code the headset shows, typed by the user (headset-control.js or, over the Internet, remote-pairing.js: enterCode).
  ipcMain.handle("newlink:pair-code", (_e, code) => ({ ok: !!((control && control.enterCode(code)) || (remote && remote.enterCode(code))) }));
  // "Forget the headset": its pairing only (the settings stay); it shows a code again the next time it connects.
  ipcMain.handle("newlink:unpair-headset", (_e, id) => {
    const ok = typeof id === "string" && unpairProfile(id);
    return Object.assign(profilesReply(), { ok });
  });
  ipcMain.handle("newlink:forget-headset", (_e, id) => {
    if (id === activeProfile) throw new Error("active");
    unpairProfile(id);
    profiles.split(profileFile, settings, activeProfile);
    profiles.forget(profileFile, id);
    if (viewedProfile === id || !profileFile.profiles[viewedProfile]) viewedProfile = activeProfile;
    saveSettings(["headsets.forget"]);
    sessionLog({ kind: "headset-forgotten", profile: id });
    return profilesReply();
  });
  ipcMain.handle("newlink:check-update", (_e, opts) =>
    checkForUpdate({ current: APP_INFO.version, repository: APP_INFO.repository, includePrereleases: !!(opts && opts.includePrereleases) }));
  ipcMain.handle("newlink:open-viewer", () => logger.openViewer());
  // What VRPL collects, picked in the VRPL tab: only its own file holds it.
  ipcMain.handle("newlink:logger-collect", async (_e, mode) => {
    let error;
    try { await logger.setCollectMode(mode); }
    catch (e) { error = String((e && e.message) || e); }
    sessionLog({ kind: "logger-collect", mode, ok: !error, error });
    return { ok: !error, logger: loggerState() };
  });
  // VRPL's version (VRPL tab): GitHub is asked only when the user clicks, and what the check found is what gets installed.
  let loggerFound = null;
  ipcMain.handle("newlink:logger-check-update", async () => {
    loggerFound = await loggerUpdate.check({ current: loggerUpdate.versionOf(logger.bundledExe()) });
    return { status: loggerFound.status, error: loggerFound.error, version: (loggerFound.latest || {}).version };
  });
  ipcMain.handle("newlink:logger-update", async () => {
    if (loggerUpdating || !loggerFound || !loggerFound.archive) return { ok: false };
    const { latest: { version }, archive, current } = loggerFound;
    loggerUpdating = true;
    let error;
    try { await loggerUpdate.install({ dir: path.dirname(logger.bundledExe()), version, archive, stop: () => logger.stopForUpdate() }); }
    catch (e) { error = String((e && e.message) || e); }
    finally { loggerUpdating = false; }
    sessionLog({ kind: "logger-update", from: current, to: version, ok: !error, error });
    if (!error) loggerFound = null;
    await syncLogger();   // records again, with the new version or the old one
    sendToWindow("newlink:logger", loggerState());
    return { ok: !error, version };
  });
  // The recorded sessions in Explorer (created when empty, so the button always opens something).
  ipcMain.handle("newlink:open-sessions-folder", async () => {
    const dir = logger.sessionsDir();
    try { fs.mkdirSync(dir, { recursive: true }); } catch (_) { /* openPath reports it */ }
    const error = await shell.openPath(dir);
    if (error) sessionLog({ kind: "error", where: "open-sessions-folder", message: error });
    return { opened: !error };
  });
  // Performance tab: the last analysis of this PC, and a new one on request (about a minute and a half, no headset).
  ipcMain.handle("newlink:performance", () => ({
    analysis: performance.load(performance.analysisFile(app.getPath("appData"))),
    available: fs.existsSync(ANALYZER_EXE), running: analysisRunning,
  }));
  ipcMain.handle("newlink:performance-run", async () => {
    if (analysisRunning) return { ok: false, reason: "running" };
    // The stream (SteamVR with NewLink's driver, or the desktop mode) uses the same hardware encoder: measured
    // together, the results would be wrong.
    service.steamvrRunning = (await processes()).has("vrserver.exe");
    if (service.steamvrRunning) return { ok: false, reason: "steamvr" };
    if (desktopProc) return { ok: false, reason: "desktop" };
    analysisRunning = true;
    sessionLog({ kind: "performance-start" });
    try {
      const analysis = await performance.run({ exe: ANALYZER_EXE, file: performance.analysisFile(app.getPath("appData")),
        rates: performance.ratesFor(driverValues().refreshRate),
        onProgress: (p) => sendToWindow("newlink:performance-progress", p) });
      sessionLog({ kind: "performance-done", seconds: analysis.seconds });
      return { ok: true, analysis };
    } catch (e) {
      sessionLog({ kind: "error", where: "performance", message: String(e.message || e) });
      return { ok: false, reason: "failed", message: String(e.message || e) };
    } finally { analysisRunning = false; }
  });
  // Diagnostics tab: a read-only check of this PC (src/service/diagnostics.js), and a report to attach to an issue.
  ipcMain.handle("newlink:diagnostics", async () => {
    const facts = await diagnosticFacts();
    return { facts, findings: diagnostics.checks(facts) };   // the window hides the ones the user chose to ignore
  });
  ipcMain.handle("newlink:diagnostics-report", async () => {
    const [facts, more, live] = await Promise.all([diagnosticFacts(), diagnostics.collectMore(run),
      control ? control.headsetLog() : ""]);
    Object.assign(facts, more);
    const findings = diagnostics.checks(facts, []);
    const en = readJson(path.join(ROOT, "locales", "en.json")) || {};
    const vrserver = steamvrLog();
    const logs = diagnostics.reportLogs({
      session: diagnostics.tail(SESSION_LOG, 256 << 10),
      kept: diagnostics.tail(KEPT_SESSION, 4 << 20),
      headset: live || diagnostics.tail(KEPT_HEADSET, 256 << 10),
      runtime: diagnostics.tail(path.join(process.env.LOCALAPPDATA || "", "NewLink", "openxr-runtime.log")),
      vrserver: vrserver ? diagnostics.tail(vrserver, 4 << 20) : "",
      previous: vrserver ? diagnostics.tail(path.join(path.dirname(vrserver), "vrserver.previous.txt"), 2 << 20) : "",
    });
    const text = diagnostics.report(facts, findings, { app: APP_INFO, en: en.strings || en, logs });
    const file = path.join(app.getPath("userData"), "logs", "newlink-report-" + new Date().toISOString().replace(/[:.]/g, "-") + ".txt");
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, text);
    shell.showItemInFolder(file);
    return { ok: true, file };
  });
  ipcMain.handle("newlink:open-external", (_e, target) => {
    const repo = "https://github.com/" + APP_INFO.repository;
    if (target === "vb-cable") { shell.openExternal("https://vb-audio.com/Cable/"); return { opened: true }; }
    const url = target === "issues" ? repo + "/issues" : String(target || "");
    if (!url.startsWith("https://github.com/")) return { opened: false };   // only GitHub links (and VB-CABLE's page)
    shell.openExternal(url);
    return { opened: true };
  });
  // The Library tab: { action: "get" | "scan" | "add-folder" | "add-game" | "remove-folder" | "hide" | "remove", ... }.
  ipcMain.handle("newlink:library", async (_e, a) => {
    const lib = settings.library;
    const act = a && a.action;
    if (act === "scan" && hasRuntime()) await scanLibrary();
    if (act === "add-folder" || act === "add-game") {
      const folder = act === "add-folder";
      const r = await dialog.showOpenDialog(win, folder ? { properties: ["openDirectory"] }
        : { properties: ["openFile"], filters: [{ name: "Windows", extensions: ["exe"] }] });
      const picked = !r.canceled && r.filePaths[0];
      if (!picked) return libraryView();
      if (folder && !lib.folders.some((f) => f.toLowerCase() === picked.toLowerCase())) lib.folders.push(picked);
      if (!folder && !lib.games.some((g) => g.exe.toLowerCase() === picked.toLowerCase())) {
        lib.games.push({ name: path.basename(picked, path.extname(picked)), exe: picked, args: [] });
      }
      saveSettings([folder ? "library.folders" : "library.games"]);
      if (folder) {   // only this folder is scanned: its games join those found before
        const games = await library.scanFolder(picked).catch(() => []);
        const ids = new Set(games.map((g) => g.id));
        settings.library.found = (settings.library.found || []).filter((g) => !ids.has(g.id)).concat(games);
        saveSettings(["library.found"]);
        libraryChanged();
        return Object.assign(libraryView(), { added: games.length });
      }
    }
    if (act === "remove-folder" && typeof a.folder === "string") {
      lib.folders = lib.folders.filter((f) => f !== a.folder);
      // Its games leave with it (those found in it, not Steam's).
      const inside = (g) => g.source === "folder" && g.exe.toLowerCase().startsWith(a.folder.toLowerCase() + path.sep);
      lib.found = (lib.found || []).filter((g) => !inside(g));
      saveSettings(["library.folders", "library.found"]);
    }
    if (act === "hide" && typeof a.id === "string") {
      lib.hidden = lib.hidden.filter((h) => h !== a.id).concat(a.hidden ? [a.id] : []);
      saveSettings(["library.hidden"]);
    }
    if (act === "remove" && typeof a.id === "string") {
      // Added by hand: forgotten; found by a scan: kept out, so that the next scan does not bring it back.
      if (a.id.startsWith("game:")) lib.games = lib.games.filter((g) => "game:" + g.exe.toLowerCase() !== a.id);
      else if (!lib.removed.includes(a.id)) lib.removed.push(a.id);
      saveSettings(["library.games", "library.removed"]);
    }
    if (act === "cover-reset" && typeof a.id === "string" && lib.covers[a.id]) {   // back to Steam's cover, or "?"
      const own = lib.covers[a.id];
      if (path.dirname(own) === path.join(path.dirname(SETTINGS_FILE), "covers")) fs.rmSync(own, { force: true });
      delete lib.covers[a.id];
      saveSettings(["library.covers"]);
    }
    if (act === "cover" && typeof a.id === "string") {
      // The user's own image (PNG or JPEG), copied next to the settings: the original may move or go.
      const r = await dialog.showOpenDialog(win, { properties: ["openFile"], filters: [{ name: "Images", extensions: ["png", "jpg", "jpeg"] }] });
      const picked = !r.canceled && r.filePaths[0];
      if (!picked) return libraryView();
      if (nativeImage.createFromPath(picked).isEmpty()) return Object.assign(libraryView(), { coverError: true });
      const dir = path.join(path.dirname(SETTINGS_FILE), "covers");
      fs.mkdirSync(dir, { recursive: true });
      const file = path.join(dir, require("crypto").createHash("sha1").update(a.id).digest("hex").slice(0, 16) + "-" + Date.now() +
        path.extname(picked).toLowerCase());
      fs.copyFileSync(picked, file);
      const old = lib.covers[a.id];
      if (old && path.dirname(old) === dir) fs.rmSync(old, { force: true });
      lib.covers[a.id] = file;
      saveSettings(["library.covers"]);
    }
    if (act !== "get") libraryChanged();
    return libraryView();
  });
  ipcMain.handle("newlink:launch-steamvr", async (_e, opts) => {
    if (service.steamvrRunning) return Object.assign({ restarted: true }, await restartSteamVR());
    return launchSteamVRNow({ restartSteam: !!(opts && opts.restartSteam) });
  });
  // Answer to the close dialog: "all" also stops the stream to the headset; "app" leaves the stream running in SteamVR's
  // NewLink driver; "restart" is "app" and NewLink opens again (to pick up changed files).
  ipcMain.handle("newlink:close-app", async (_e, choice) => {
    if (choice !== "all" && choice !== "app" && choice !== "restart") return { ok: false };
    sessionLog({ kind: "close", choice });
    // "all": NewLink and the stream to the headset stop, SteamVR stays open (NewLink can be started again).
    if (choice === "all") setStreamStopped(true);
    // The desktop streamer ends with NewLink, after its "exit" can be heard: the driver takes the headset back now.
    else if (desktopProc) setStreamStopped(false);
    if (choice === "restart") app.relaunch({ args: process.argv.slice(1).filter((a) => a !== "--relaunched" && a !== STARTUP_ARG).concat("--relaunched") });
    keepCable = choice === "restart" || (choice === "app" && closeWanted());
    closeAnswered = true;
    app.quit();
    return { ok: true };
  });
  const timer = setInterval(() => superviseService().catch(() => {}), 4000);
  // The headset menu's volume and microphone reach the audio tab within a second.
  const audioTimer = setInterval(() => { try { followHeadsetAudio(); } catch (_) { /* next second */ } }, 1000);
  win.on("closed", () => { clearInterval(timer); clearInterval(audioTimer); });
}

function loggerState() {
  // Until the logger moves them, sessions recorded under its previous name stay in the old folder.
  const dir = [logger.sessionsDir(), path.join(process.env.LOCALAPPDATA || "", "VRSessionLogger", "sessions")]
    .find((d) => fs.existsSync(d)) || logger.sessionsDir();
  const sessions = LoggerControl.listSessions(dir);
  const last = sessions.length ? readJson(path.join(sessions[sessions.length - 1].dir, "session.json")) : null;
  const version = loggerUpdate.versionOf(logger.exe() || "");
  return {
    running: !!service.loggerRunning, enabled: !!(settings && settings.logger && settings.logger.enabled),
    available: !!logger.exe(), version, updatable: fs.existsSync(logger.bundledExe()),
    collect: logger.collectMode(), collectable: !!version && compareVersions(version, COLLECT_SINCE) >= 0,
    sessions: sessions.length,
    lastSession: last ? { durationMin: last.duration_s ? Math.round(last.duration_s / 60) : undefined,
      freezes: (last.counts || {}).freeze_suspects, crashes: (last.counts || {}).process_crashes } : undefined,
  };
}

// ------------------------------------------------------------------ notification area (general.tray)
// With this option, NewLink has an icon next to the clock and its minimised window leaves the taskbar.
let tray = null;
let trayTexts = { open: "Open NewLink", quit: "Close NewLink" };   // until the page sends its own
function showWindow() {
  const win = service.win;
  if (!win || win.isDestroyed()) return;
  if (win.isMinimized()) win.restore();
  win.show();
  win.focus();
}
function updateTray() {
  if (!settings.general.tray || quitting) {
    if (tray) tray.destroy();
    tray = null;
    return;
  }
  try {
    if (!tray) {
      tray = new Tray(path.join(ROOT, "assets", "newlink.ico"));
      tray.setToolTip(APP_INFO.name);
      tray.on("click", showWindow);
    }
    tray.setContextMenu(Menu.buildFromTemplate([
      { label: trayTexts.open, click: showWindow },
      { type: "separator" },
      // While something streams, the close dialog asks what happens to the stream.
      { label: trayTexts.quit, click: () => { if (closeWanted() || desktopProc) service.win.close(); else app.quit(); } },
    ]));
  } catch (e) { sessionLog({ kind: "error", where: "tray", message: String(e) }); }   // the window then stays in the taskbar
}

// ------------------------------------------------------------------ window and lifecycle
let gotLock = app.requestSingleInstanceLock();
// Restarted from the close dialog: the instance that restarted this one may still be closing, wait for it (10 s at most).
if (!gotLock && process.argv.includes("--relaunched")) {
  const until = Date.now() + 10000, pause = new Int32Array(new SharedArrayBuffer(4));
  while (!gotLock && Date.now() < until) { Atomics.wait(pause, 0, 0, 200); gotLock = app.requestSingleInstanceLock(); }
}
if (!gotLock) app.quit();
app.whenReady().then(() => {
  if (!gotLock) return;   // quitting: the instance already running keeps its files and its window
  protocol.handle("newlink", (req) => {
    const u = new URL(req.url);
    const file = path.normalize(path.join(ROOT, decodeURIComponent(u.pathname)));
    if (!file.startsWith(ROOT + path.sep)) return new Response("forbidden", { status: 403 });
    return net.fetch(pathToFileURL(file).toString());
  });
  setStreamStopped(false);   // a stream stopped by "close everything" comes back with NewLink
  settings = loadSettings();
  try { saveSettings(); } catch (e) { sessionLog({ kind: "error", where: "saveSettings", message: String(e) }); /* keep the settings in memory */ }
  try { if (removeOldFingersDriver()) sessionLog({ kind: "old-fingers-driver-removed" }); } catch (_) { /* next start */ }
  syncLogger();
  gpuNames();
  syncCable();   // left on by a crash or a reboot: off again unless a headset connects
  audioDevices().catch(() => {});   // ready when the window asks for its first state
  processes().then((p) => { service.steamvrRunning = p.has("vrserver.exe"); syncEngine(); }).catch(() => {});
  updateTray();
  // Restarted from the close dialog, the window comes back where the user was.
  const minimized = startedAtLogin || (settings.general.startMinimized && !process.argv.includes("--relaunched"));
  const win = new BrowserWindow({
    show: !(minimized && tray),
    width: 1200, height: 820, minWidth: 820, minHeight: 600, title: APP_INFO.name, backgroundColor: "#eef1fb",
    autoHideMenuBar: true, icon: path.join(ROOT, "assets", "newlink.ico"),
    // No Windows title bar: the page draws to the top edge (its .titlebar strip moves the window) and Windows keeps its
    // own minimise, maximise and close buttons over it, coloured for the theme (newlink:title-bar).
    titleBarStyle: "hidden", titleBarOverlay: { color: "#00000000", symbolColor: "#191b2e", height: 36 },
    webPreferences: { preload: path.join(__dirname, "preload.js"), contextIsolation: true, sandbox: true, nodeIntegration: false },
  });
  service.win = win;
  if (minimized && !tray) win.minimize();   // in the taskbar, out of the way
  win.on("minimize", () => { if (tray) win.hide(); });
  win.webContents.setWindowOpenHandler(() => ({ action: "deny" }));
  win.webContents.on("will-navigate", (e, url) => { if (!url.startsWith("newlink://")) e.preventDefault(); });
  registerIpc(win);
  win.loadURL("newlink://app/app/ui/index.html");
  if (hotspotWanted()) hotspot.set(true);
  powerMonitor.on("resume", () => { if (hotspotWanted()) hotspot.set(true); });   // the PC's sleep turned it off
  superviseService().catch(() => {});
  // Closing the window asks first: close or restart NewLink and, while SteamVR streams through NewLink's driver
  // (which goes on without this app), whether to stop the stream too.
  win.on("close", (e) => {
    if (quitting || closeAnswered) return;
    e.preventDefault();
    showWindow();
    sendToWindow("newlink:close-request", { streaming: closeWanted() });
  });
  app.on("second-instance", showWindow);
});

let quitting = false;
let closeAnswered = false;
// Only a SteamVR whose headset NewLink's driver took streams through NewLink: one started by Quest Link, Virtual Desktop
// or another streaming app (NewLink's driver loaded but inactive) gets the plain close or restart choice.
function closeWanted() { return !!service.steamvrRunning && readDriverActive() === true; }
app.on("before-quit", (e) => {
  if (quitting) return;
  e.preventDefault();
  quitting = true;
  if (tray) updateTray();   // the icon goes at once, not after the clean-up below
  const routerPort = remote ? remote.stop() : null;   // takes its opening on the router back
  remote = null;
  if (control) { control.stop(); control = null; }
  writeSession(null);
  // The logger closes its current session before exiting; only stopped if NewLink started it.
  Promise.allSettled([logger.stop(), routerPort, hotspot.set(false), cable && !keepCable && cable.release()]).finally(() => app.quit());
});
app.on("window-all-closed", () => app.quit());
