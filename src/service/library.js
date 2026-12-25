"use strict";
// The Library (docs/openxr-library.md): the user's OpenXR games, started on NewLink's own OpenXR runtime instead of
// SteamVR. Three sources: the installed Steam games that use OpenXR (found by themselves), the games in the folders
// the user scanned, and games added one by one. settings.library keeps the folders, the added games and the hidden
// ones; the found games are scanned again at each start.
const fs = require("fs");
const path = require("path");
const { spawn } = require("child_process");

// Files that mark an OpenXR game: the OpenXR loader (Unity, Unreal, native games) or Unity's OpenXR plugin. Unity's
// Unity.XR.OpenXR.Features.*.dll alone does not count: they are left in games without a VR mode.
const MARKERS = new Set(["openxr_loader.dll", "unityopenxr.dll"]);
// Executables that are never the game itself.
const NOT_GAME = /crash|unins|setup|redist|prereq|dxsetup|easyanticheat|eac_|battleye|launcherhelper|cefprocess|ue4prereq/i;

/** Steam's text VDF (libraryfolders.vdf, appmanifest_*.acf) as nested objects; keys as written. */
function parseVdf(text) {
  const root = {};
  const stack = [root];
  let key = null;
  const re = /"((?:[^"\\]|\\.)*)"|([{}])|\/\/[^\n]*/g;
  let m;
  while ((m = re.exec(text))) {
    const top = stack[stack.length - 1];
    if (m[2] === "{") { const o = {}; top[key] = o; stack.push(o); key = null; }
    else if (m[2] === "}") { if (stack.length > 1) stack.pop(); }
    else if (m[1] !== undefined) {
      const s = m[1].replace(/\\(.)/g, "$1");
      if (key === null) key = s; else { top[key] = s; key = null; }
    }
  }
  return root;
}

const readText = (f) => fs.promises.readFile(f, "utf8").catch(() => null);

/** True when the folder (or its subfolders, a few levels down) holds an OpenXR marker file. */
async function usesOpenXr(dir, depth = 6, budget = { n: 20000 }) {
  let entries;
  try { entries = await fs.promises.readdir(dir, { withFileTypes: true }); } catch (_) { return false; }
  budget.n -= entries.length;
  for (const e of entries) if (e.isFile() && MARKERS.has(e.name.toLowerCase())) return true;
  if (depth <= 0 || budget.n <= 0) return false;
  for (const e of entries) {
    if (e.isDirectory() && await usesOpenXr(path.join(dir, e.name), depth - 1, budget)) return true;
  }
  return false;
}

/** The game's own .exe at the top of its folder: Unity's (next to <name>_Data), else the largest one. */
async function mainExe(dir) {
  let entries;
  try { entries = await fs.promises.readdir(dir, { withFileTypes: true }); } catch (_) { return null; }
  const exes = entries.filter((e) => e.isFile() && /\.exe$/i.test(e.name) && !NOT_GAME.test(e.name)).map((e) => e.name);
  const names = new Set(entries.map((e) => e.name.toLowerCase()));
  const unity = exes.find((x) => names.has(x.slice(0, -4).toLowerCase() + "_data"));
  if (unity) return path.join(dir, unity);
  let best = null, size = -1;
  for (const x of exes) {
    const s = (await fs.promises.stat(path.join(dir, x)).catch(() => ({ size: 0 }))).size;
    if (s > size) { best = x; size = s; }
  }
  return best ? path.join(dir, best) : null;
}

/** Steam's library folders, from steamapps/libraryfolders.vdf (Steam's own folder first). */
async function steamLibraries(steamDir) {
  const dirs = [path.normalize(steamDir)];
  const text = await readText(path.join(steamDir, "steamapps", "libraryfolders.vdf"));
  const folders = text ? (parseVdf(text).libraryfolders || {}) : {};
  for (const v of Object.values(folders)) {
    const p = v && typeof v === "object" ? v.path : null;
    if (p && !dirs.some((d) => d.toLowerCase() === path.normalize(p).toLowerCase())) dirs.push(path.normalize(p));
  }
  return dirs;
}

/** Steam's own cover of a game (portrait, 600x900), from its local library cache, or null. */
async function steamCover(steamDir, appid) {
  const cache = path.join(steamDir, "appcache", "librarycache");
  const old = path.join(cache, appid + "_library_600x900.jpg");   // Steam's layout until 2024
  if (await fs.promises.access(old).then(() => true, () => false)) return old;
  const dir = path.join(cache, String(appid));
  let subs = [];
  try { subs = await fs.promises.readdir(dir, { withFileTypes: true }); } catch (_) { return null; }
  for (const s of subs) {
    const f = s.isDirectory() ? path.join(dir, s.name, "library_capsule.jpg") : s.name === "library_capsule.jpg" ? path.join(dir, s.name) : null;
    if (f && await fs.promises.access(f).then(() => true, () => false)) return f;
  }
  return null;
}

const SPLIT_HEAD = 44;   // bytes before the index of a split appinfo file (readAppInfo)

/**
 * What Steam's own cache (binary: appcache/appinfo/appinfo_00.vdf to _ff.vdf, or one appcache/appinfo.vdf in older
 * clients) says of these apps: whether they support VR ("openxrsupport", "openvrsupport", "onlyvrsupport", "controllervr" or
 * "playareavr" in "common") and their VR launch entry (the one of type "openxr", else "vr", e.g. Phasmophobia.exe --enable-vr).
 * Map appid -> {vr, openxr, exe, args}; empty when the files are missing or of an unknown version (known: 27 to 2A; 29
 * keeps its key names in a table at the end, 2A, the split files' version, between its index and its data).
 */
async function steamAppInfo(steamDir, appids) {
  const out = new Map();
  const cache = path.join(steamDir, "appcache"), split = path.join(cache, "appinfo");
  // The split files first: an old appinfo.vdf left behind by an update must not win over them.
  const names = await fs.promises.readdir(split).catch(() => []);
  const files = names.filter((f) => /^appinfo_[0-9a-f]{2}\.vdf$/i.test(f)).map((f) => path.join(split, f));
  for (const f of files.length ? files : [path.join(cache, "appinfo.vdf")]) {
    const buf = await fs.promises.readFile(f).catch(() => null);
    if (buf) readAppInfo(buf, appids, out);
  }
  return out;
}

/** Adds what one appinfo file says of these apps to `out` (steamAppInfo). */
function readAppInfo(buf, appids, out) {
  try {
    const magic = buf.readUInt32LE(0);
    if (magic < 0x07564427 || magic > 0x0756442a) return;
    let off = 8, keys = null;
    if (magic === 0x07564429) {
      off = 16;
      let p = Number(buf.readBigInt64LE(8));
      const n = buf.readUInt32LE(p);
      p += 4;
      keys = [];
      for (let i = 0; i < n; i++) { const z = buf.indexOf(0, p); keys.push(buf.toString("utf8", p, z)); p = z + 1; }
    }
    if (magic === 0x0756442a) {
      keys = buf.toString("utf8", SPLIT_HEAD + buf.readUInt32LE(20), SPLIT_HEAD + buf.readUInt32LE(20) + buf.readUInt32LE(28)).split("\0");
    }
    // Binary key-values: a type byte (0 section, 1 string, 2 int32, 3 float, 7/10 64-bit, 8 end), its key, its value.
    const kv = (p, end) => {
      const o = {};
      while (p < end) {
        const t = buf[p++];
        if (t === 8) return [o, p];
        let key;
        if (keys) { key = keys[buf.readUInt32LE(p)]; p += 4; } else { const z = buf.indexOf(0, p); key = buf.toString("utf8", p, z); p = z + 1; }
        if (t === 0) { const [c, q] = kv(p, end); o[key] = c; p = q; }
        else if (t === 1) { const z = buf.indexOf(0, p); o[key] = buf.toString("utf8", p, z); p = z + 1; }
        else if (t === 2 || t === 3) { o[key] = t === 2 ? buf.readInt32LE(p) : buf.readFloatLE(p); p += 4; }
        else if (t === 7 || t === 10) { p += 8; }
        else throw new Error("appinfo.vdf: value type " + t);
      }
      return [o, p];
    };
    const add = (id, p, end) => {
      const [o] = kv(p, end);
      const a = o.appinfo || o;
      const c = a.common || {};
      const flag = (k) => c[k] !== undefined && String(c[k]) !== "0";
      // Windows' entries only: VRChat's "openxr" one is its Android app.
      const launches = Object.values((a.config && a.config.launch) || {})
        .filter((l) => l && l.executable && /windows|^$/.test((l.config && l.config.oslist) || ""));
      const launch = launches.find((l) => l.type === "openxr") || launches.find((l) => l.type === "vr");
      out.set(id, {
        vr: ["openxrsupport", "openvrsupport", "onlyvrsupport"].some(flag) || !!c.controllervr || !!c.playareavr,
        openxr: flag("openxrsupport"),
        exe: launch ? String(launch.executable) : null,
        args: launch && launch.arguments ? splitArgs(String(launch.arguments)) : [],
      });
    };
    if (magic === 0x0756442a) {
      // Header: magic, universe, file number, file count, apps, index bytes, keys, key table bytes, data bytes, 8 more.
      // Index: 80 bytes an app, starting with its id, then its data's offset and size.
      // Data: SHA-1, then the key-values.
      const data = SPLIT_HEAD + buf.readUInt32LE(20) + buf.readUInt32LE(28);
      for (let i = 0, p = SPLIT_HEAD; i < buf.readUInt32LE(16); i++, p += 80) {
        const id = buf.readUInt32LE(p), at = data + buf.readUInt32LE(p + 4);
        if (appids.has(id)) add(id, at + 20, at + buf.readUInt32LE(p + 8));
      }
      return;
    }
    // Each app: id, size of the rest, then state, last update, token, SHA-1, change number, [SHA-1 of the data], data.
    const head = 4 + 4 + 8 + 20 + 4 + (magic >= 0x07564428 ? 20 : 0);
    while (off + 8 <= buf.length) {
      const id = buf.readUInt32LE(off);
      if (!id) break;
      const next = off + 8 + buf.readUInt32LE(off + 4);
      if (appids.has(id)) add(id, off + 8 + head, next);
      off = next;
    }
  } catch (_) { /* a newer or damaged file: what was read so far */ }
}

/** Command line arguments as Windows splits them: spaces, and double quotes around one that has spaces. */
function splitArgs(s) {
  return (s.match(/"[^"]*"|\S+/g) || []).map((a) => a.replace(/^"|"$/g, ""));
}

/** The installed Steam games that use OpenXR: [{id, name, exe, args, appid, source: "steam"}]. */
async function scanSteam(steamDir) {
  if (!steamDir) return [];
  const installed = [];
  for (const lib of await steamLibraries(steamDir)) {
    const apps = path.join(lib, "steamapps");
    let files = [];
    try { files = (await fs.promises.readdir(apps)).filter((f) => /^appmanifest_\d+\.acf$/i.test(f)); } catch (_) { continue; }
    for (const f of files) {
      const st = (parseVdf((await readText(path.join(apps, f))) || "").AppState) || {};
      if (st.appid && st.installdir) installed.push({ appid: Number(st.appid), name: st.name || st.installdir, dir: path.join(apps, "common", st.installdir) });
    }
  }
  const info = await steamAppInfo(steamDir, new Set(installed.map((g) => g.appid)));
  const games = [];
  for (const g of installed) {
    // Steam's word when it has one: VR games only (Unity leaves its OpenXR files in flat games too), OpenXR ones
    // (said by Steam, or by their files; OpenVR-only games stay with SteamVR), started with their VR launch entry.
    const i = info.get(g.appid);
    if (i && !i.vr) continue;
    if (!(i && i.openxr) && !(await usesOpenXr(g.dir))) continue;
    const vrExe = i && i.exe ? path.join(g.dir, i.exe) : null;
    const exe = vrExe && fs.existsSync(vrExe) ? vrExe : await mainExe(g.dir);
    if (!exe) continue;
    games.push({ id: "steam:" + g.appid, name: g.name, exe, args: i && exe === vrExe ? i.args : [], appid: g.appid, source: "steam",
      cover: await steamCover(steamDir, g.appid) });
  }
  return games;
}

/** The OpenXR games in a folder the user picked: the folder itself, or each of its subfolders. */
async function scanFolder(dir) {
  const one = async (d) => {
    const exe = await mainExe(d);
    return exe && (await usesOpenXr(d)) ? { id: "folder:" + exe.toLowerCase(), name: path.basename(d), exe, args: [], source: "folder" } : null;
  };
  const self = await one(dir);
  if (self) return [self];
  let entries = [];
  try { entries = await fs.promises.readdir(dir, { withFileTypes: true }); } catch (_) { return []; }
  const games = [];
  for (const e of entries) if (e.isDirectory()) { const g = await one(path.join(dir, e.name)); if (g) games.push(g); }
  return games;
}

// The Library's own picture settings (the headset's Library > Settings): render size per eye and bitrate ranges.
const RENDER = { eyeMin: 1440, eyeMax: 3168, eyeStep: 96, mbpsMin: 20, mbpsMax: 200, mbpsStep: 10 };
const snap = (v, min, max, step) => Math.min(max, Math.max(min, min + Math.round((Number(v) - min) / step) * step));
/** The render settings in use: the Library's own, else the streaming tab's (`fallback`: {eyeSize, mbps}). */
function renderSettings(lib, fallback) {
  const r = (lib && lib.render) || {};
  return {
    eyeSize: snap(r.eyeSize || fallback.eyeSize, RENDER.eyeMin, RENDER.eyeMax, RENDER.eyeStep),
    mbps: snap(r.mbps || fallback.mbps, RENDER.mbpsMin, RENDER.mbpsMax, RENDER.mbpsStep),
    audio: r.audio !== false,
  };
}

/**
 * settings.library with every field present: { folders: [], games: [{name, exe, args}], hidden: [id], render, found }.
 * found: the games the last scan found, kept so that NewLink scans only at its very first start and when asked
 * (null: never scanned).
 */
function normalize(lib) {
  const l = lib && typeof lib === "object" ? lib : {};
  return {
    found: Array.isArray(l.found) ? l.found.filter((g) => g && typeof g.exe === "string" && typeof g.id === "string") : null,
    render: l.render && typeof l.render === "object" ? l.render : {},
    folders: Array.isArray(l.folders) ? l.folders.filter((f) => typeof f === "string") : [],
    games: Array.isArray(l.games) ? l.games.filter((g) => g && typeof g.exe === "string") : [],
    hidden: Array.isArray(l.hidden) ? l.hidden.filter((h) => typeof h === "string") : [],
    removed: Array.isArray(l.removed) ? l.removed.filter((h) => typeof h === "string") : [],   // found games taken out
    covers: l.covers && typeof l.covers === "object" ? l.covers : {},   // the user's own images, by game id
  };
}

/** The whole list, sorted by name: found games (Steam, folders) then added ones, each with `hidden`. */
function buildList(lib, found) {
  const l = normalize(lib);
  const added = l.games.map((g) => ({ id: "game:" + g.exe.toLowerCase(), name: g.name || path.basename(g.exe, ".exe"),
    exe: g.exe, args: Array.isArray(g.args) ? g.args : [], source: "manual" }));
  const seen = new Set();
  const out = [];
  for (const g of [...added, ...found]) {   // a game added by hand wins over the same .exe found by a scan
    const key = g.exe.toLowerCase();
    if (seen.has(key) || l.removed.includes(g.id)) continue;
    seen.add(key);
    const own = typeof l.covers[g.id] === "string" ? l.covers[g.id] : null;
    out.push(Object.assign({}, g, { hidden: l.hidden.includes(g.id), cover: own || g.cover || null, ownCover: !!own }));
  }
  return out.sort((a, b) => a.name.localeCompare(b.name));
}

/** Everything found: the Steam games and those of each scanned folder. */
async function scanAll(lib, steamDir) {
  const found = await scanSteam(steamDir).catch(() => []);
  for (const f of normalize(lib).folders) found.push(...(await scanFolder(f).catch(() => [])));
  return found;
}

/**
 * Starts a game on NewLink's runtime (method A): its .exe directly, with XR_RUNTIME_JSON, and for a Steam game its
 * app id, so that it neither restarts itself through Steam (which would start SteamVR) nor fails its Steam check.
 */
function launch(game, runtimeJson, o = {}) {
  const env = Object.assign({}, process.env, { XR_RUNTIME_JSON: runtimeJson });
  if (game.appid) env.SteamAppId = env.SteamGameId = String(game.appid);
  const p = (o.spawn || spawn)(game.exe, game.args || [], { cwd: path.dirname(game.exe), env, detached: true, stdio: "ignore" });
  if (p.unref) p.unref();
  return p;
}

/** The refresh rate the runtime server asks of the headset: the streaming tab's, if the headset offers it (any, when it
 * has not said which); 0 keeps the headset's own. */
function runtimeFps(rate, offered) {
  const fps = Math.round(Number(rate) || 0);
  if (fps <= 0) return 0;
  return !offered || !offered.length || offered.some((x) => Math.round(x) === fps) ? fps : 0;
}

module.exports = { RENDER, renderSettings, runtimeFps, parseVdf, usesOpenXr, mainExe, steamLibraries, steamCover, steamAppInfo, splitArgs, scanSteam, scanFolder, scanAll, normalize, buildList, launch };
