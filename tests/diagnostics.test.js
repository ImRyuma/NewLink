"use strict";
const assert = require("assert");
const { gpuVendor, isIntegrated, hybridGpus, findSoftware, collect, checks, report, scrub, steamvrInfo, reportLogs, splitMeasures, summary, scrubLog, lastSession, collectMore } = require("../src/service/diagnostics");

const ps = (obj) => async () => JSON.stringify(obj);
const base = {
  gpus: [{ name: "NVIDIA GeForce RTX 4070 Laptop GPU", pnp: "PCI/VEN_10DE&DEV_2860", driver: "32.0.16.2140", status: "OK" },
    { name: "Virtual Desktop Monitor", pnp: "ROOT/DISPLAY/0000", driver: "9.39", status: "Error" }],
  profiles: [{ name: "Freebox", alias: "Ethernet", category: "Public" }, { name: "Tailscale", alias: "Tailscale", category: "Private" }],
  adapters: [{ name: "Ethernet", desc: "Realtek PCIe GbE Family Controller", media: "802.3", virtual: false },
    { name: "Tailscale", desc: "Tailscale Tunnel", media: "Unspecified", virtual: true }],
  route: "Ethernet",
  xrLayers: ["C:/Program Files/OpenXR-Toolkit/XR_APILAYER_MBUCCHIA_toolkit.json"],
};

module.exports = [
  ["tells GPU vendors apart and leaves virtual adapters out", () => {
    assert.strictEqual(gpuVendor("PCI/VEN_10DE&DEV_2860"), "NVIDIA");
    assert.strictEqual(gpuVendor("PCI/VEN_1002&DEV_164E"), "AMD");
    assert.strictEqual(gpuVendor("PCI/VEN_8086&DEV_A7A0"), "Intel");
    assert.strictEqual(gpuVendor("ROOT/DISPLAY/0000"), null);
  }],
  ["finds known software by process or by the file it installs", () => {
    const found = findSoftware(new Set(["steelseriessonar.exe", "explorer.exe", "rtss.exe"]), (f) => /FBNetFlt/.test(f)).map((s) => s.id);
    assert.deepStrictEqual(found.sort(), ["lenovoNetFilter", "rtss", "sonar"]);
  }],
  ["turns the facts into findings, worst first", async () => {
    const d = await collect({ run: ps(base), processes: new Set(["steelseriessonar.exe"]), exists: () => false,
      steamvr: { installed: true, running: true, driver: "on", driverActive: false },
      driverLive: { gpu: "NVIDIA GeForce RTX 4070 Laptop GPU", encoder: "NVIDIA HEVC Encoder MFT", codec: "hevc", error: "" },
      headset: { name: "A8110", telemetry: { wifi: { mhz: 2437, rssiDbm: -50 } } } });
    const f = checks(d);
    const ids = f.map((x) => x.id);
    assert.deepStrictEqual(f.map((x) => x.level), f.map((x) => x.level).slice().sort((a, b) =>
      ["error", "warn", "info", "ok"].indexOf(a) - ["error", "warn", "info", "ok"].indexOf(b)), "sorted by level");
    assert.ok(ids.includes("sw:sonar") && ids.includes("headsetBand") && ids.includes("xr:openxrToolkit"));
    assert.strictEqual(f.find((x) => x.id === "steamvr").key, "app.diag.steamvr.notNewLink");
    assert.strictEqual(f.find((x) => x.id === "publicNetwork").vars.name, "Freebox", "the profile of the adapter in use");
    assert.ok(ids.includes("vpnAdapter"), "Tailscale up, but not the route");
    assert.ok(!ids.includes("vpnRoute"));
    assert.ok(ids.includes("pcWired"));
    assert.ok(!ids.some((i) => i.startsWith("gpu:Virtual")), "virtual display adapters are not GPUs");
    assert.strictEqual(f.find((x) => x.id === "encoder").level, "ok");
    // Ignored warnings go; errors and good news stay.
    assert.ok(!checks(d, ["sw:sonar"]).some((x) => x.id === "sw:sonar"));
  }],
  ["reports an encoder error, a VPN route and a PC on Wi-Fi", async () => {
    const vpn = Object.assign({}, base, { route: "NordLynx", adapters: base.adapters.concat([{ name: "NordLynx", desc: "NordLynx Tunnel", media: "Unspecified" }]) });
    const d = await collect({ run: ps(vpn), processes: new Set(), exists: () => false, steamvr: { installed: true, driver: "on" },
      driverLive: { gpu: "AMD Radeon", error: "no hardware HEVC encoder on AMD Radeon" } });
    const f = checks(d);
    assert.strictEqual(f[0].id, "encoder");
    assert.strictEqual(f[0].level, "error");
    assert.ok(f.some((x) => x.id === "vpnRoute"));
    const wifi = Object.assign({}, base, { adapters: [{ name: "Wi-Fi", desc: "Intel Wi-Fi 6E AX211", media: "Native 802.11" }], route: "Wi-Fi", profiles: [] });
    const w = checks(await collect({ run: ps(wifi), processes: new Set(), exists: () => false, steamvr: { installed: true, driver: "on" } }));
    assert.ok(w.some((x) => x.id === "pcWifi"));
    assert.strictEqual(w.find((x) => x.id === "encoder").level, "info", "not checked yet");
  }],
  ["warns about encoder sharing, traffic shapers, background recording and GPU scheduling", async () => {
    const win = Object.assign({}, base, { hags: 2, backgroundRecording: true });
    const d = await collect({ run: ps(win), processes: new Set(["obs64.exe", "cfosspeed.exe", "msiafterburner.exe", "wallpaper64.exe"]),
      exists: () => false, steamvr: { installed: true, driver: "on" } });
    const f = checks(d);
    const by = (id) => f.find((x) => x.id === id);
    assert.strictEqual(by("sw:recorder").vars.names, "obs64.exe");
    assert.strictEqual(by("sw:trafficShaper").level, "warn");
    assert.ok(by("sw:afterburner") && by("sw:wallpaper"));
    assert.strictEqual(by("backgroundRecording").level, "warn");
    assert.strictEqual(by("hags").level, "info");
    const off = checks(await collect({ run: ps(Object.assign({}, base, { hags: 1, backgroundRecording: false })), processes: new Set(),
      exists: () => false, steamvr: { installed: true, driver: "on" } }));
    assert.ok(!off.some((x) => x.id === "hags" || x.id === "backgroundRecording"), "HwSchMode 1 is off");
  }],
  ["has a translation for every finding", () => {
    const { KNOWN_SOFTWARE } = require("../src/service/diagnostics");
    for (const lang of ["en", "fr"]) { // other languages are completed at release
      const t = require("../locales/" + lang + ".json");
      const keys = KNOWN_SOFTWARE.map((s) => "app.diag.sw." + s.id).concat(["app.diag.gpu.hags", "app.diag.gpu.backgroundRecording"]);
      for (const k of keys) assert.ok(t[k] && t[k + ".desc"], lang + ": " + k);
    }
  }],
  ["survives PowerShell failing", async () => {
    const d = await collect({ run: async () => { throw new Error("no powershell"); }, processes: new Set(), exists: () => false, steamvr: {} });
    assert.deepStrictEqual(d.gpus, []);
    assert.strictEqual(checks(d)[0].key, "app.diag.steamvr.missing");
  }],
  ["writes a report without the Windows user name", async () => {
    const d = await collect({ run: ps(base), processes: new Set(), exists: () => false, steamvr: { installed: true, driver: "on" } });
    const text = report(d, checks(d), { app: { name: "NewLink", version: "1.2.3" }, en: { "app.diag.steamvr.ready": "Ready" },
      logs: { "session.log": "C:/Users/jdoe/AppData/Roaming/NewLink/x\nline 2" } });
    assert.ok(text.startsWith("NewLink 1.2.3 diagnostic report"));
    assert.ok(text.includes("Performance test: none"));
    d.performance = { date: "2026-12-26", system: { gpus: [{ name: "A" }, { name: "B", vramMB: 8000, tested: true }] },
      runs: [{ size: 1408, fps: 72, ok: false, busyP99Ms: 19 }, { size: 1632, fps: 72, ok: false, error: "skipped" }] };
    assert.ok(report(d, []).includes("on B (8000 MB), 1408@72 19 ms too slow, 1632@72 not run"));
    assert.ok(text.includes("[ok] Ready"));
    assert.strictEqual(scrub("C:/Users/jdoe/x and jdoe", "jdoe"), "C:/Users/<user>/x and <user>");
  }],
  ["reads SteamVR's version, the settings that matter and the other drivers", () => {
    const files = {
      "appmanifest_250820.acf": '"AppState"\n{\n\t"buildid"\t\t"25998080"\n\t"BetaKey"\t\t"beta"\n}',
      "steamvr.vrsettings": JSON.stringify({ steamvr: { lastVersionNotice: "2.19.5", motionSmoothing: false, installID: "123", supersampleScale: 1.5 },
        driver_newlink: { enable: true }, driver_vrlink: { enable: false }, driver_lighthouse: { enable: true }, dashboard: { x: 1 } }),
    };
    const info = steamvrInfo({ runtime: "C:/S/steamapps/common/SteamVR", config: "C:/S/config", read: (f) => files[f.replace(/\\/g, "/").split("/").pop()] });
    assert.deepStrictEqual(info, { build: "25998080", beta: "beta", version: "2.19.5", settings: { motionSmoothing: false, supersampleScale: 1.5 },
      drivers: { newlink: true, vrlink: false, lighthouse: true } }, "no install id; only driver sections");
    assert.deepStrictEqual(steamvrInfo({ runtime: "x", config: "y", read: () => { throw new Error("none"); } }),
      { build: null, beta: null, version: null, settings: {}, drivers: {} });
  }],
  ["keeps the start of a session, its problems and SteamVR's errors once each", () => {
    const nl = (t, m) => `Tue Dec 01 2026 ${t} [Info] - newlink: [NewLink] ${m}`;
    const vrserver = [nl("10:00:00", "driver started (old)"), nl("11:00:00", "driver started (eye 2208 px)"), nl("11:00:01", "encoder: NVIDIA"),
      ...Array.from({ length: 300 }, (_, i) => nl("11:01:00", "video: " + i + " frames")), nl("11:02:00", "app link: cannot connect to x"),
      "Tue Dec 01 2026 11:00:00 [Error] - Unable to load driver VirtualDesktop", "Tue Dec 01 2026 11:05:00 [Error] - Unable to load driver VirtualDesktop",
      "Tue Dec 01 2026 11:05:00 [Error] - [Input] LoadActionManifest failed"].join("\n");
    const session = ['t1 {"kind":"headset-capabilities","app":"1"}', 't2 {"kind":"control"}', 't3 {"kind":"headset-capabilities","app":"1"}',
      't4 {"kind":"headset-capabilities","app":"2"}'].join("\n");
    const out = reportLogs({ vrserver, session });
    const start = out["vrserver.txt, NewLink: start of the session"];
    assert.ok(start.includes("driver started (eye 2208 px)") && start.includes("encoder: NVIDIA") && !start.includes("(old)"), "the last session's start");
    assert.ok(out["vrserver.txt, NewLink: problems in the session"].includes("cannot connect"));
    const rest = (start + "\n" + out["vrserver.txt, NewLink: the rest of the session, statistics thinned"]).split("\n");
    assert.strictEqual(rest.filter((l) => l.includes("video:")).length, 40, "the same statistics line, 40 times out of 300");
    assert.ok(rest.some((l) => l.includes("video: 0 ")) && rest.some((l) => l.includes("video: 299 ")), "from the first to the last");
    assert.ok(rest.some((l) => l.includes("cannot connect")), "events are all kept");
    // The headset's measures come after its log; an older app sends the log alone.
    const seconds = Array.from({ length: 1000 }, (_, i) => `t${i},90`);
    const both = "NewLink: line\n=== measures ===\ntime_utc,fps\n" + seconds.join("\n") + "\n";
    const h = reportLogs({ headset: both }), measures = h["Headset's measures, the last 15 minutes"].split("\n");
    assert.strictEqual(h["Headset app's log, statistics thinned"], "NewLink: line");
    assert.deepStrictEqual([measures.length, measures[0], measures[1], measures[900]], [901, "time_utc,fps", "t100,90", "t999,90"]);
    assert.strictEqual(splitMeasures(both).csv.split("\n").length, 1002, "the CSV file has them all");
    assert.deepStrictEqual(splitMeasures("NewLink: line"), { log: "NewLink: line", csv: "" });
    // SteamVR ran with another driver since: the session kept when it closed is used.
    const kept = reportLogs({ vrserver: "x [Error] - other", kept: lastSession(vrserver) });
    assert.ok(kept["last SteamVR session with NewLink, NewLink: start of the session"].includes("encoder: NVIDIA"));
    assert.strictEqual(lastSession("x [Error] - other"), "", "nothing of NewLink: the kept one stays");
    assert.strictEqual(out["vrserver.txt, SteamVR errors"], "Tue Dec 01 2026 11:05:00 [Error] - Unable to load driver VirtualDesktop (x2)");
    assert.strictEqual(out["NewLink session.log"].split("\n").length, 3, "the same capabilities are kept once");
  }],
  ["sums up the stream, warns about a laptop on battery and hides the PC's and the network's names", async () => {
    const d = await collect({ run: ps(Object.assign({}, base, { cpu: [{ name: "Ryzen 9" }], ramGb: 32, battery: { percent: 40, onMains: false },
      powerPlan: "Balanced" })), processes: new Set(["virtualdesktop.streamer.exe"]),
      steamvr: { installed: true }, streamSettings: { eyeSize: "2208", encodeSize: "1632", warpEdgePercent: "25", codec: "hevc",
        bitrateKbps: "75000", foveaGaze: "1", foveaZone: "30", foveaOutside: "40" }, steamvrInfo: { version: "2.19.5", build: "1", drivers: { newlink: true, vrlink: true } } });
    const found = checks(d);
    assert.ok(found.some((f) => f.id === "onBattery" && f.level === "warn" && f.vars.percent === 40));
    assert.deepStrictEqual(found.find((f) => f.id === "sw:otherStreamer").vars, { names: "virtualdesktop.streamer.exe" });
    const lines = summary(d, { app: { version: "1.0" } }).join("\n");
    assert.ok(lines.includes("foveated (30 % sharp, the rest at 40 %)") && lines.includes("150 Mb/s adaptive"));
    assert.ok(lines.includes("ON BATTERY (40 %)") && lines.includes("other drivers on: vrlink"));
    const text = report(d, found, { app: { version: "1.0" }, en: { "app.diag.net.public": "The network \"{name}\" is Public" } });
    assert.ok(!text.includes("Freebox") && text.includes("<network>"));
    assert.strictEqual(scrub("on MYPC as jdoe", "jdoe", "MYPC"), "on <pc> as <user>");
  }],
  ["hides Internet and MAC addresses and headset ids in the logs, not versions in the facts", () => {
    assert.strictEqual(scrubLog("to 192.168.1.20, 203.0.113.5:9949, 2001:db8:12:3400::5 aa:bb:cc:dd:ee:ff hs-0123456789abcdef"),
      "to 192.168.1.20, <address>:9949, <address> <mac> hs-0123");
    assert.strictEqual(scrub("c:\\users\\JDOE\\x", "jdoe", ""), "c:\\users\\<user>\\x", "any case");
    assert.ok(report({ at: "", gpus: [{ name: "A", vendor: "AMD", driver: "31.0.15.99" }] }, [], { logs: { a: "203.0.113.5" } }).includes("31.0.15.99"));
  }],
  ["adds Windows' crash events and the GPU's state, and does without them", async () => {
    const more = await collectMore(async (exe) => (exe === "nvidia-smi.exe" ? "name, mem\r\nRTX, 8001 MHz\r\n" : '[{"what":"nvlddmkm 153","count":2,"last":"2026-12-26 10:00:00"}]'));
    assert.deepStrictEqual(more.nvidia, ["name, mem", "RTX, 8001 MHz"]);
    assert.ok(summary(more).join("\n").includes("nvlddmkm 153 x2 (last 2026-12-26 10:00:00)"));
    assert.deepStrictEqual(await collectMore(async () => { throw new Error("no"); }), { events: null, nvidia: null });
  }],
  ["tells integrated graphics from dedicated cards", () => {
    const g = (vendor, name) => ({ vendor, name });
    assert.ok(isIntegrated(g("AMD", "AMD Radeon(TM) 610M")));
    assert.ok(isIntegrated(g("AMD", "AMD Radeon(TM) Graphics")));
    assert.ok(isIntegrated(g("AMD", "AMD Radeon 780M Graphics")));
    assert.ok(!isIntegrated(g("AMD", "AMD Radeon RX 7600M XT")));
    assert.ok(!isIntegrated(g("AMD", "AMD Radeon PRO W7600")));
    assert.ok(isIntegrated(g("Intel", "Intel(R) UHD Graphics 770")));
    assert.ok(isIntegrated(g("Intel", "Intel(R) Arc(TM) Graphics")));
    assert.ok(!isIntegrated(g("Intel", "Intel(R) Arc(TM) A770 Graphics")));
    assert.ok(!isIntegrated(g("NVIDIA", "NVIDIA GeForce RTX 4070 Laptop GPU")));
  }],
  ["warns about hybrid graphics only when both chips are working", async () => {
    const igpu = { name: "AMD Radeon(TM) 610M", pnp: "PCI/VEN_1002&DEV_164E", driver: "32.0", status: "OK" };
    const hybrid = await collect({ run: ps(Object.assign({}, base, { gpus: base.gpus.concat([igpu]) })), processes: new Set(), exists: () => false, steamvr: { installed: true } });
    const f = checks(hybrid).find((x) => x.id === "hybridGpu");
    assert.strictEqual(f.level, "warn");
    assert.deepStrictEqual(f.vars, { integrated: "AMD Radeon(TM) 610M", discrete: "NVIDIA GeForce RTX 4070 Laptop GPU" });
    assert.ok(!checks(hybrid, ["hybridGpu"]).some((x) => x.id === "hybridGpu"));
    const dgpuOnly = await collect({ run: ps(base), processes: new Set(), exists: () => false, steamvr: { installed: true } });
    assert.ok(!checks(dgpuOnly).some((x) => x.id === "hybridGpu"));
    assert.strictEqual(hybridGpus([{ vendor: "AMD", name: "AMD Radeon(TM) Graphics", status: "OK" }]), null);   // iGPU alone
  }],
];
