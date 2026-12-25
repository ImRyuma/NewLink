"use strict";
const assert = require("assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const lib = require("../src/service/library");

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), "newlink-library-"));
const put = (file, text = "") => { fs.mkdirSync(path.dirname(file), { recursive: true }); fs.writeFileSync(file, text); };

/**
 * A Steam appinfo.vdf in format 29 (key names in a table at the end), or with `split` one of the split files that
 * replaced it (format 2A): apps = {appid: nested object}.
 */
function appInfo(apps, split) {
  const keys = [];
  const key = (k) => { let i = keys.indexOf(k); if (i < 0) { keys.push(k); i = keys.length - 1; } const b = Buffer.alloc(4); b.writeUInt32LE(i); return b; };
  const kv = (o) => Buffer.concat(Object.entries(o).map(([k, v]) => typeof v === "object"
    ? Buffer.concat([Buffer.from([0]), key(k), kv(v), Buffer.from([8])])
    : typeof v === "number" ? Buffer.concat([Buffer.from([2]), key(k), (() => { const b = Buffer.alloc(4); b.writeInt32LE(v); return b; })()])
    : Buffer.concat([Buffer.from([1]), key(k), Buffer.from(v + "\0")])));
  if (split) {
    let at = 0;
    const parts = Object.entries(apps).map(([id, o]) => {
      const data = Buffer.concat([Buffer.alloc(20, 0xee), kv({ appinfo: o }), Buffer.from([8])]);
      const index = Buffer.alloc(80);
      index.writeUInt32LE(Number(id), 0); index.writeUInt32LE(at, 4); index.writeUInt32LE(data.length, 8);
      at += data.length;
      return { index, data };
    });
    const table = Buffer.from(keys.map((k) => k + "\0").join(""));
    const head = Buffer.alloc(44);
    // The index of some real files is 4 bytes longer than their apps.
    [0x0756442a, 1, 0, 256, parts.length, parts.length * 80 + 4, keys.length, table.length, at].forEach((v, i) => head.writeUInt32LE(v, i * 4));
    return Buffer.concat([head, ...parts.map((p) => p.index), Buffer.alloc(4), table, ...parts.map((p) => p.data)]);
  }
  const entries = Object.entries(apps).map(([id, o]) => {
    const data = Buffer.concat([Buffer.alloc(4 + 4 + 8 + 20 + 4 + 20), kv({ appinfo: o }), Buffer.from([8])]);
    const h = Buffer.alloc(8);
    h.writeUInt32LE(Number(id), 0); h.writeUInt32LE(data.length, 4);
    return Buffer.concat([h, data]);
  });
  const body = Buffer.concat([...entries, Buffer.alloc(4)]);   // appid 0 ends the list
  const table = Buffer.concat([(() => { const b = Buffer.alloc(4); b.writeUInt32LE(keys.length); return b; })(), ...keys.map((k) => Buffer.from(k + "\0"))]);
  const head = Buffer.alloc(16);
  head.writeUInt32LE(0x07564429, 0); head.writeUInt32LE(1, 4); head.writeBigInt64LE(BigInt(16 + body.length), 8);
  return Buffer.concat([head, body, table]);
}

module.exports = [
  ["parses Steam's text VDF, escaped paths included", () => {
    const v = lib.parseVdf('"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"D:\\\\Games\\\\Steam" // comment\n\t\t"apps" { "1" "2" }\n\t}\n}');
    assert.strictEqual(v.libraryfolders["0"].path, "D:\\Games\\Steam");
    assert.deepStrictEqual(v.libraryfolders["0"].apps, { 1: "2" });
  }],
  ["asks the headset for the streaming tab's refresh rate when it offers it", () => {
    assert.strictEqual(lib.runtimeFps(90, [72, 80, 90, 120]), 90);   // Quest 3, which starts at 72 Hz
    assert.strictEqual(lib.runtimeFps(120, [72, 90]), 0);            // Quest Pro: keeps its own
    assert.strictEqual(lib.runtimeFps(89.9, null), 90);              // capabilities not known yet
    assert.strictEqual(lib.runtimeFps(undefined, [90]), 0);
  }],
  ["finds the Steam games that use OpenXR, in every library, with known VR options", async () => {
    // Without appinfo.vdf: by their files only.
    const steam = tmp(), other = tmp();
    put(path.join(steam, "steamapps", "libraryfolders.vdf"),
      `"libraryfolders" { "0" { "path" "${steam.replace(/\\/g, "\\\\")}" } "1" { "path" "${other.replace(/\\/g, "\\\\")}" } }`);
    // Phasmophobia: Unity, OpenXR plugin deep in its _Data folder.
    put(path.join(steam, "steamapps", "appmanifest_739630.acf"), '"AppState" { "appid" "739630" "name" "Phasmophobia" "installdir" "Phasmophobia" }');
    const phasmo = path.join(steam, "steamapps", "common", "Phasmophobia");
    put(path.join(phasmo, "Phasmophobia.exe"));
    put(path.join(phasmo, "UnityCrashHandler64.exe"));
    put(path.join(phasmo, "Phasmophobia_Data", "Plugins", "x86_64", "UnityOpenXR.dll"));
    put(path.join(steam, "appcache", "librarycache", "739630", "5bf30e86", "library_capsule.jpg"), "jpg");
    put(path.join(steam, "appcache", "librarycache", "2_library_600x900.jpg"), "jpg");   // Steam's older layout
    // A flat game without OpenXR, in the second library: left out.
    put(path.join(other, "steamapps", "appmanifest_1.acf"), '"AppState" { "appid" "1" "name" "Flat" "installdir" "Flat" }');
    put(path.join(other, "steamapps", "common", "Flat", "Flat.exe"));
    put(path.join(other, "steamapps", "common", "Flat", "Flat_Data", "Managed", "Unity.XR.OpenXR.Features.MockRuntime.dll"));
    // An Unreal game in the second library: the loader under Engine/Binaries/ThirdParty.
    put(path.join(other, "steamapps", "appmanifest_2.acf"), '"AppState" { "appid" "2" "name" "Unreal VR" "installdir" "UVR" }');
    put(path.join(other, "steamapps", "common", "UVR", "UVR.exe"), "x");
    put(path.join(other, "steamapps", "common", "UVR", "Engine", "Binaries", "ThirdParty", "OpenXR", "win64", "openxr_loader.dll"));
    const games = await lib.scanSteam(steam);
    assert.deepStrictEqual(games.map((g) => [g.id, g.name, path.basename(g.exe), g.args]),
      [["steam:739630", "Phasmophobia", "Phasmophobia.exe", []], ["steam:2", "Unreal VR", "UVR.exe", []]]);
    assert.deepStrictEqual(games.map((g) => path.basename(g.cover)), ["library_capsule.jpg", "2_library_600x900.jpg"]);
    // With Steam's appinfo.vdf: VR games only, started with their VR launch entry; a flat game with OpenXR files
    // (Unity leaves them) is left out, an OpenXR one Steam vouches for needs no files.
    put(path.join(other, "steamapps", "appmanifest_3.acf"), '"AppState" { "appid" "3" "name" "Flat Unity" "installdir" "FU" }');
    put(path.join(other, "steamapps", "common", "FU", "FU.exe"));
    put(path.join(other, "steamapps", "common", "FU", "FU_Data", "Plugins", "openxr_loader.dll"));
    put(path.join(other, "steamapps", "appmanifest_4.acf"), '"AppState" { "appid" "4" "name" "Said VR" "installdir" "SV" }');
    put(path.join(other, "steamapps", "common", "SV", "bin", "game.exe"));
    const said = {
      739630: { common: { name: "Phasmophobia", openxrsupport: 1, controllervr: { steamvr: 1 } },
        config: { launch: { 0: { executable: "Phasmophobia.exe", type: "default" }, 3: { executable: "Phasmophobia.exe", arguments: "--enable-vr", type: "vr" } } } },
      2: { common: { name: "Unreal VR", playareavr: { standing: 1 } } },
      3: { common: { name: "Flat Unity", controller_support: "full" } },
      4: { common: { name: "Said VR", openxrsupport: 1 }, config: { launch: { 0: { executable: "game.apk", type: "openxr", config: { oslist: "android" } }, 1: { executable: "bin\\old.exe", type: "vr" }, 2: { executable: "bin\\game.exe", arguments: '-vr "a b"', type: "openxr", config: { oslist: "windows" } } } } },
    };
    const check = async () => {
      const vr = await lib.scanSteam(steam);
      assert.deepStrictEqual(vr.map((g) => [g.id, path.relative(path.join(other, "steamapps", "common"), g.exe).replace(/^\.\.[\\/].*[\\/]/, ""), g.args]),
        [["steam:739630", "Phasmophobia.exe", ["--enable-vr"]], ["steam:2", "UVR\\UVR.exe", []], ["steam:4", "SV\\bin\\game.exe", ["-vr", "a b"]]]);
    };
    put(path.join(steam, "appcache", "appinfo.vdf"), appInfo(said));
    await check();
    // The split files, which win over an old appinfo.vdf left behind.
    put(path.join(steam, "appcache", "appinfo.vdf"), appInfo({}));
    const { 739630: phasmoSaid, ...rest } = said;
    put(path.join(steam, "appcache", "appinfo", "appinfo_5f.vdf"), appInfo({ 739630: phasmoSaid }, true));
    put(path.join(steam, "appcache", "appinfo", "appinfo_a0.vdf"), appInfo(rest, true));
    await check();
    fs.rmSync(steam, { recursive: true, force: true });
    fs.rmSync(other, { recursive: true, force: true });
  }],
  ["scans a folder of games, or a game's own folder", async () => {
    const dir = tmp();
    put(path.join(dir, "GameA", "GameA.exe"));
    put(path.join(dir, "GameA", "openxr_loader.dll"));
    put(path.join(dir, "NotVr", "NotVr.exe"));
    assert.deepStrictEqual((await lib.scanFolder(dir)).map((g) => g.name), ["GameA"]);
    assert.deepStrictEqual((await lib.scanFolder(path.join(dir, "GameA"))).map((g) => g.name), ["GameA"]);
    fs.rmSync(dir, { recursive: true, force: true });
  }],
  ["merges found and added games, the added one winning, hidden ones marked", () => {
    const found = [{ id: "steam:1", name: "Zed", exe: "C:\\G\\zed.exe", args: [], source: "steam" },
      { id: "folder:c:\\g\\b.exe", name: "B", exe: "C:\\G\\b.exe", args: [], source: "folder" }];
    const list = lib.buildList({ games: [{ name: "My B", exe: "c:\\g\\B.exe" }], hidden: ["steam:1"], folders: 3 }, found);
    assert.deepStrictEqual(list.map((g) => [g.name, g.source, g.hidden]), [["My B", "manual", false], ["Zed", "steam", true]]);
    assert.deepStrictEqual(lib.normalize(null), { found: null, render: {}, folders: [], games: [], hidden: [], removed: [], covers: {} });
    // A found game taken out stays out; the user's own image wins over Steam's.
    const out = lib.buildList({ removed: ["folder:c:\\g\\b.exe"], covers: { "steam:1": "C:\\mine.png" } },
      [Object.assign({ cover: "C:\\steam.jpg" }, found[0]), found[1]]);
    assert.deepStrictEqual(out.map((g) => [g.name, g.cover, g.ownCover]), [["Zed", "C:\\mine.png", true]]);
    assert.deepStrictEqual(lib.normalize({ found: [found[0], { exe: 3 }] }).found, [found[0]], "kept scan results, checked");
  }],
  ["render settings: the Library's own, else the streaming tab's, kept in range and on the slider's steps", () => {
    assert.deepStrictEqual(lib.renderSettings({}, { eyeSize: 2208, mbps: 100 }), { eyeSize: 2208, mbps: 100, audio: true });
    assert.deepStrictEqual(lib.renderSettings({ render: { eyeSize: 2600, mbps: 500, audio: false } }, { eyeSize: 2208, mbps: 100 }),
      { eyeSize: 2592, mbps: 200, audio: false });
    assert.strictEqual(lib.renderSettings({ render: { eyeSize: 100 } }, { eyeSize: 2208, mbps: 100 }).eyeSize, 1440);
  }],
  ["starts a game with NewLink's runtime and its Steam app id", () => {
    let got;
    lib.launch({ exe: "C:\\G\\p.exe", args: ["--enable-vr"], appid: 739630 }, "C:\\nl\\newlink-openxr.json",
      { spawn: (exe, args, o) => { got = { exe, args, o }; return {}; } });
    assert.strictEqual(got.exe, "C:\\G\\p.exe");
    assert.deepStrictEqual(got.args, ["--enable-vr"]);
    assert.strictEqual(got.o.cwd, "C:\\G");
    assert.strictEqual(got.o.env.XR_RUNTIME_JSON, "C:\\nl\\newlink-openxr.json");
    assert.strictEqual(got.o.env.SteamAppId, "739630");
    assert.strictEqual(got.o.env.SteamGameId, "739630");
  }],
];
