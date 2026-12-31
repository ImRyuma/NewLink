// NewLink interface. Talks to the app through window.newlink (preload bridge, or demo-bridge.js when the
// page is opened on its own). Changes are sent as dotted keys ({"game.bitrate.hd": 200}); the app turns them into
// the NewLink driver's settings (src/service/engine.js).
"use strict";
(function () {
  const api = window.newlink;
  const $ = (id) => document.getElementById(id);
  const LANGS = ["en", "fr", "de", "es", "it", "pt-BR", "ru", "ja", "ko", "zh-CN"];
  const store = {
    get(k, d) { try { const v = localStorage.getItem("newlink.ui." + k); return v === null ? d : JSON.parse(v); } catch (_) { return d; } },
    set(k, v) { try { localStorage.setItem("newlink.ui." + k, JSON.stringify(v)); } catch (_) { /* private mode */ } },
  };

  let L = {}, EN = {}, presetData = null;   // presets.json
  let state = { settings: {}, headset: {}, stats: {}, logger: {} };
  const history = { fps: [], latencyMs: [], bitrateMbps: [], gpu: [] };
  let page = "home", tab = store.get("tab", "streaming");

  const t = (key, vars) => {
    let s = key in L ? L[key] : key in EN ? EN[key] : key;
    if (vars) for (const [k, v] of Object.entries(vars)) s = s.split("{" + k + "}").join(String(v));
    return s;
  };
  // ------------------------------------------------------------ headset profiles
  // Each registered headset has its own settings (src/config/profiles.js). The window shows one profile (viewed): the
  // connected headset's, or another one edited while it is offline; the session always keeps the connected one's.
  const profs = () => state.profiles || { headsets: [], viewed: "default", active: "default", connected: null };
  const entryOf = (id) => profs().headsets.find((h) => h.id === id) || null;
  const modelById = (id) => (window.NewLinkModels.MODELS.find((m) => m.id === id) || {}).name || null;
  function headsetLabel(h) {
    if (!h) return t("app.profiles.default");
    return h.customName || modelById(h.modelId) || h.reportedName || t("app.profiles.unknown");
  }
  // Where a headset was seen: older NewLink versions gave it a second identity, told apart until merged.
  const viaLabel = (h) => (h && h.via && h.via.length === 1 ? t("app.profiles.via." + h.via[0]) : "");
  const profileLabel = (id) => { const h = entryOf(id); return headsetLabel(h) + (viaLabel(h) ? " · " + viaLabel(h) : ""); };
  const viewingOther = () => !!profs().connected && profs().viewed !== profs().connected;
  /** What the shown headset reported about itself (NewLink headset app), live when it is the connected one. */
  function viewedCaps() {
    const p = profs();
    if (p.viewed === p.connected && state.headset && state.headset.capabilities) return state.headset.capabilities;
    const e = entryOf(p.viewed);
    return (e && e.capabilities) || null;
  }
  const model = () => {
    const p = profs();
    if (p.viewed === p.active) return window.NewLinkModels.identify(state.headset && state.headset.name);
    const e = entryOf(p.viewed);
    return window.NewLinkModels.identify(e ? modelById(e.modelId) || e.reportedName : null);
  };
  const get = (dotted) => dotted.split(".").reduce((o, k) => (o == null ? undefined : o[k]), state.settings);
  const setLocal = (dotted, value) => {
    const keys = dotted.split(".");
    let o = state.settings;
    for (const k of keys.slice(0, -1)) o = o[k] = (o[k] && typeof o[k] === "object") ? o[k] : {};
    o[keys[keys.length - 1]] = value;
  };
  // Long texts: one sentence per line (shown with white-space: pre-line, app.css). Short ones stay on one line.
  const sentences = (s) => String(s).length > 110 ? String(s).replace(/([.!?])\s+(?=[A-ZÀ-ÖØ-Þ0-9])/g, "$1\n") : s;
  const el = (tag, cls, text) => { const e = document.createElement(tag); if (cls) e.className = cls; if (text !== undefined) e.textContent = text; return e; };

  // ------------------------------------------------------------ applying changes
  let toastTimer = null;
  function toast(msg) {
    const box = $("toast");
    box.textContent = msg; box.hidden = false;
    box.style.animation = "none"; void box.offsetWidth; box.style.animation = "";
    clearTimeout(toastTimer); toastTimer = setTimeout(() => { box.hidden = true; }, 2600);
  }

  // Asks a yes/no question in the app's own dialog (index.html #askDialog), in place of window.confirm.
  // Resolves to true for the OK button, false for Cancel, Escape or a click beside the dialog.
  let askAnswer = null;
  function ask(message) {
    if (askAnswer) askAnswer(false);
    const box = $("askDialog"), back = document.activeElement;
    $("askBody").textContent = message;
    box.hidden = false;
    $("askOk").focus();
    return new Promise((resolve) => {
      askAnswer = (yes) => {
        askAnswer = null; box.hidden = true;
        if (back && back.isConnected) back.focus();
        resolve(yes);
      };
    });
  }
  $("askOk").addEventListener("click", () => askAnswer && askAnswer(true));
  $("askCancel").addEventListener("click", () => askAnswer && askAnswer(false));
  $("askDialog").addEventListener("keydown", (e) => { if (e.key === "Escape" && askAnswer) { e.stopPropagation(); askAnswer(false); } });
  $("askDialog").addEventListener("mousedown", (e) => { if (e.target === e.currentTarget && askAnswer) askAnswer(false); });

  async function apply(changes, rerender = true) {
    for (const [k, v] of Object.entries(changes)) setLocal(k, v);
    if (rerender) renderAll();
    try {
      const r = await api.setSettings(changes);
      // Waits for SteamVR to restart (the render resolution, the codec...): a banner offers to restart it now.
      if (r && r.savedRestartSteamVR) return showRestartBanner(r.restartFor);
      toast(r && r.restartSteamVR ? t("app.toast.restart")
        : r && r.reason === "other-profile" ? t("app.toast.savedForProfile", { name: headsetLabel(entryOf(profs().viewed)) })
        : r && r.applied === false ? t("app.toast.savedOnly") : t("app.toast.applied"));
    } catch (e) { toast(t("app.toast.error", { msg: e.message || e })); }
  }

  function showRestartBanner(keys) {
    $("restartText").textContent = t((keys || []).includes("eyeSize") ? "app.restart.render" : "app.restart.other");
    $("restartBanner").hidden = false;
  }
  $("restartLater").addEventListener("click", () => { $("restartBanner").hidden = true; });
  // The home page's SteamVR button: it restarts SteamVR when it runs (and handles Steam's own trouble).
  $("restartNow").addEventListener("click", () => { $("restartBanner").hidden = true; $("steamvrBtn").click(); });

  // ------------------------------------------------------------ setting rows
  function row(title, desc, control, opts = {}) {
    const r = el("div", "row" + (opts.stack ? " stack" : ""));
    const text = el("div", "text");
    const ti = el("div", "title", title);
    if (opts.badge) ti.appendChild(el("span", "badge", opts.badge));
    text.appendChild(ti);
    if (desc) text.appendChild(el("div", "desc", sentences(desc)));
    r.appendChild(text);
    if (control) { const c = el("div", "control"); c.appendChild(control); r.appendChild(c); }
    return r;
  }

  // The headset microphone reaches Windows through a virtual audio cable, found automatically, or
  // played on an output device picked by hand.
  function micRows() {
    const a = state.audio || {};
    const onDemand = () => {
      const r = toggle("engine.cableOnDemand", t("app.engine.mic.onDemand"), t("app.engine.mic.onDemand.desc"));
      r.querySelector("input").checked = get("engine.cableOnDemand") !== false;   // on unless turned off
      return r;
    };
    const rows = [toggle("engine.micAuto", t("app.engine.mic.auto"), t("app.engine.mic.auto.desc"))];
    rows[0].querySelector("input").checked = get("engine.micAuto") !== false;  // on unless turned off
    if (get("engine.micAuto") !== false) {
      if (a.cableDisabled) rows.push(onDemand());
      if (a.cable) rows.push(row(t("app.engine.mic"), t(a.voicemeeter ? "app.engine.mic.found.voicemeeter" : "app.engine.mic.found", { cable: a.cable, mic: a.mic })));
      else if (a.cableDisabled) rows.push(row(t("app.engine.mic"), t(a.cableFailed ? "app.engine.mic.onDemand.failed" : "app.engine.mic.disabled")));
      else {
        const b = el("button", "btn subtle", t("app.engine.mic.download"));
        b.type = "button";
        b.addEventListener("click", () => api.openExternal("vb-cable"));
        rows.push(row(t("app.engine.mic"), t("app.engine.mic.missing"), b, { badge: t("app.engine.mic.badge") }));
      }
      return rows;
    }
    const cur = get("engine.micDevice") || "off";
    const options = [{ v: "off", label: t("app.engine.mic.off") }].concat((a.outputs || []).map((n) => ({ v: n, label: n })));
    if (!options.some((o) => o.v === cur)) options.push({ v: cur, label: t("app.engine.mic.absent", { name: cur }) });
    const pick = select("engine.micDevice", options, t("app.engine.mic.device"), t("app.engine.mic.device.desc"));
    pick.querySelector(".dd").value = cur;  // "" (never chosen) shows as Off
    rows.push(pick);
    if (a.cableDisabled && cur.includes("VB-Audio Virtual Cable")) rows.push(onDemand());
    return rows;
  }

  function toggle(keys, title, desc) {
    keys = [].concat(keys);
    const label = el("label", "switch");
    const input = el("input"); input.type = "checkbox"; input.checked = !!get(keys[0]);
    input.addEventListener("change", () => { const ch = {}; for (const k of keys) ch[k] = input.checked; apply(ch); });
    label.append(input, el("span"));
    input.setAttribute("aria-label", title);
    return row(title, desc, label);
  }

  // A switch that cannot be on with `other`: turning it on while `other` is on asks first (warnKey), then turns
  // `other` off.

  function segmented(key, options, onPick, current) {
    const seg = el("div", "segmented");
    const cur = current !== undefined ? current : get(key);
    for (const o of options) {
      const b = el("button", String(cur) === String(o.v) ? "on" : "", o.label);
      b.type = "button";
      if (o.disabled) { b.disabled = true; b.title = o.title || ""; }
      b.addEventListener("click", () => (onPick ? onPick(o.v) : apply({ [key]: o.v })));
      seg.appendChild(b);
    }
    return seg;
  }

  function slider(key, min, max, step, fmt, title, desc, opts = {}) {
    const wrap = el("div", "control-inner");
    const input = el("input"); input.type = "range"; input.min = min; input.max = max; input.step = step;
    const v0 = get(key) == null ? NaN : Number(get(key));   // never set: opts.fallback, the value the engine uses
    input.value = opts.value !== undefined ? opts.value : Number.isFinite(v0) ? v0 : (opts.fallback !== undefined ? opts.fallback : min);
    const out = el("span", "value-out", fmt(Number(input.value)));
    const fill = () => input.style.setProperty("--fill", ((input.value - min) / (max - min) * 100) + "%");
    fill();
    input.addEventListener("input", () => { out.textContent = fmt(Number(input.value)); fill(); if (opts.onInput) opts.onInput(Number(input.value)); });
    input.addEventListener("change", () => (opts.onChange ? opts.onChange(Number(input.value)) : apply({ [key]: Number(input.value) }, !!opts.rerender)));
    input.setAttribute("aria-label", title);
    wrap.append(input, out);
    wrap.style.display = "flex"; wrap.style.alignItems = "center"; wrap.style.gap = "10px";
    return row(title, desc, wrap, opts);
  }

  /**
   * Drop-down list drawn in the app's own style (a <select> opens a list Windows draws in its own). Options are
   * {v, label, sub}: sub is a second, smaller line. Like a <select>, it has .value and fires "change".
   * With an array as value, several options can be ticked (at least one): the list stays open while ticking, and
   * "change" fires once it closes, .value being the array of ticked values. opts.count(n): the button's text when
   * more than one is ticked (one ticked shows like a single choice).
   */
  function dropdown(options, value, ariaLabel, opts = {}) {
    const multi = Array.isArray(value);
    let ticked = multi ? value.map(String) : [], changed = false;
    const root = el("div", opts.menu ? "dd dd-menu" : "dd");
    const btn = el("button", "dd-btn");
    btn.type = "button";
    btn.setAttribute("aria-haspopup", "listbox");
    btn.setAttribute("aria-expanded", "false");
    btn.setAttribute("aria-label", ariaLabel);
    const cur = el("span", "dd-cur");
    btn.appendChild(cur);
    const list = el("div", "dd-list");
    list.setAttribute("role", "listbox");
    list.hidden = true;
    root.append(btn, list);
    let val = String(value), active = -1, watch = 0;
    const items = options.map((o, i) => {
      const it = el("div", "dd-item");
      it.setAttribute("role", "option");
      it.appendChild(el("span", "dd-label", o.label));
      if (o.sub) it.appendChild(el("span", "dd-sub", o.sub));
      it.addEventListener("click", () => pick(i));
      it.addEventListener("pointermove", () => mark(i));
      list.appendChild(it);
      return it;
    });
    if (multi) list.setAttribute("aria-multiselectable", "true");
    const isOn = (x) => (multi ? ticked.includes(String(x.v)) : String(x.v) === val);
    const text = (o) => (o ? o.label + (o.sub ? " · " + o.sub : "") : "");
    const show = () => {
      if (opts.menu) {   // an action menu: the button keeps its symbol, nothing stays ticked
        cur.textContent = opts.menu;
        btn.title = ariaLabel;
        return;
      }
      const on = options.filter(isOn);
      cur.textContent = !multi ? text(options.find((x) => String(x.v) === val))
        : on.length === 1 || !opts.count ? on.map(text).join(", ") : opts.count(on.length);
      btn.title = multi ? on.map(text).join("\n") : cur.textContent;
      options.forEach((x, i) => items[i].setAttribute("aria-selected", String(isOn(x))));
    };
    const mark = (i) => {
      active = i;
      items.forEach((it, k) => it.classList.toggle("active", k === i));
      if (items[i]) items[i].scrollIntoView({ block: "nearest" });
    };
    const outside = (e) => { if (!root.contains(e.target) && !list.contains(e.target)) close(); };
    function place() {
      // On the page itself while open (the glass cards would clip it and shift its fixed position), under the
      // button, lined up with its right edge when it would not fit from its left one; above it when there is no room.
      const r = btn.getBoundingClientRect();
      list.style.minWidth = Math.max(r.width, 220) + "px";
      const w = list.offsetWidth;
      list.style.left = Math.max(8, r.left + w <= window.innerWidth - 8 ? r.left : r.right - w) + "px";
      const below = window.innerHeight - r.bottom - 8;
      list.style.top = (below >= Math.min(list.scrollHeight, 320) ? r.bottom + 6 : Math.max(8, r.top - 6 - list.offsetHeight)) + "px";
    }
    function open() {
      if (!list.hidden) return;
      document.body.appendChild(list);
      // The settings are redrawn when the state changes: a list whose button went away goes with it.
      watch = setInterval(() => { if (!root.isConnected) close(); }, 250);
      list.hidden = false;
      root.classList.add("open");
      btn.setAttribute("aria-expanded", "true");
      place();
      mark(Math.max(0, options.findIndex(isOn)));
      document.addEventListener("pointerdown", outside, true);
      window.addEventListener("scroll", onScroll, true);
      window.addEventListener("resize", close);
    }
    // Scrolling the page closes the list (it would float away from its button); scrolling inside it does not.
    const onScroll = (e) => { if (e.target !== list) close(); };
    function close() {
      if (list.hidden) return;
      list.hidden = true;
      clearInterval(watch);
      root.appendChild(list);
      root.classList.remove("open");
      btn.setAttribute("aria-expanded", "false");
      document.removeEventListener("pointerdown", outside, true);
      window.removeEventListener("scroll", onScroll, true);
      window.removeEventListener("resize", close);
      if (multi && changed) { changed = false; root.dispatchEvent(new Event("change")); }
    }
    function pick(i) {
      if (multi) {
        const v = String(options[i].v);
        const next = ticked.includes(v) ? ticked.filter((x) => x !== v) : ticked.concat(v);
        if (!next.length) return;  // at least one
        ticked = options.map((x) => String(x.v)).filter((x) => next.includes(x));
        changed = true;
        show();
        return;
      }
      close();
      btn.focus();
      if (opts.menu) { opts.onPick(options[i].v); return; }
      const v = String(options[i].v);
      if (v === val) return;
      val = v;
      show();
      root.dispatchEvent(new Event("change"));
    }
    btn.addEventListener("click", () => (list.hidden ? open() : close()));
    btn.addEventListener("keydown", (e) => {
      const n = items.length;
      if (e.key === "ArrowDown" || e.key === "ArrowUp") {
        e.preventDefault();
        if (list.hidden) open(); else mark((active + (e.key === "ArrowDown" ? 1 : -1) + n) % n);
      } else if ((e.key === "Enter" || e.key === " ") && !list.hidden) { e.preventDefault(); if (multi && e.key === "Enter") close(); else pick(active); }
      else if (e.key === "Escape" && !list.hidden) { e.preventDefault(); e.stopPropagation(); close(); }
      else if (e.key === "Tab") close();
    });
    Object.defineProperty(root, "value", {
      get: () => (multi ? ticked.slice() : val),
      set: (v) => { if (multi) ticked = [].concat(v).map(String); else val = String(v); show(); },
    });
    show();
    return root;
  }

  function select(key, options, title, desc, onPick) {
    const s = dropdown(options, get(key), title);
    s.addEventListener("change", () => (onPick ? onPick(s.value) : apply({ [key]: s.value })));
    return row(title, desc, s);
  }

  function group(title, rows) {
    const g = el("div", "group");
    if (title) g.appendChild(el("h4", "", title));
    const list = el("div", "list");
    rows.filter(Boolean).forEach((r) => list.appendChild(r));
    g.appendChild(list);
    return g;
  }

  function resetButton(label, defaults) {
    const wrap = el("div", "reset-wrap");
    const b = el("button", "btn subtle", label);
    b.type = "button";
    // Asked first: one stray click used to wipe a whole tab of settings.
    b.addEventListener("click", async () => { if (await ask(t("app.reset.confirm", { what: label }))) apply(Object.assign({}, defaults)); });
    wrap.appendChild(b);
    return wrap;
  }

  // Default values used by the reset buttons.
  const GAME_DEFAULTS = {
    "game.resolution": "sd", "game.bitrate.smooth": 20, "game.bitrate.sd": 60, "game.bitrate.hd": 100, "game.bitrate.ultra": 150,
    "game.bitrate.uhd": 150, "game.bitrate.uhdplus": 150, "game.adaptiveBitrate": true, "game.videoProtocol": "tcp", "game.frameSync": true, "game.spaceWarp": false, "game.videoBuffer": "1", "game.codec": "hevc", "game.tenBit": true,
    "game.sharpenRate": 0, "game.edgeCompression": false, "game.foveated": false, "game.saturation": 140,
    "game.foveaZone": 30, "game.foveaOutside": 40, "game.foveaShow": false,
    "game.edgePreset": "recommended", "game.edgeSize": 65, "game.edgeQuality": 15,
    "game.colorMode": "default", "game.superResolutionMode": "ngsr", "engine.refreshRate": 90,
  };

  // Edge compression: three presets from the lightest to the sharpest, and a custom mode with the two sliders, under an
  // advanced section. Changing one in a preset starts the custom mode from that preset. Keep in step with
  // src/service/engine.js EDGE_PRESETS, warpEncodeSize and ENCODE_MAX.
  const EDGE_PRESETS = {
    light: { size: 45, quality: 15 }, recommended: { size: 65, quality: 15 }, sharp: { size: 80, quality: 25 },
  };
  function zoneValues() {
    const set = get("game.edgePreset"), def = EDGE_PRESETS.recommended;
    if (set === "custom") return { preset: set, size: Number(get("game.edgeSize")) || def.size, quality: Number(get("game.edgeQuality")) || def.quality };
    const preset = EDGE_PRESETS[set] ? set : "recommended";
    return Object.assign({ preset }, EDGE_PRESETS[preset]);
  }
  const RENDER_WIDTH = { smooth: 1728, sd: 1920, hd: 2208, ultra: 2592, uhd: 3120, uhdplus: 3480 };   // resolutions.js
  // The picture sent per eye (engine.js warpEncodeSize): the zone plus the linearly falling sides, at most 2208 px.
  const sentSize = (width, f) => Math.min(2208, Math.ceil(width * (f.size / 100 + (1 - f.size / 100) * (1 + f.quality / 100) / 2) / 16) * 16);
  let foveaAdvancedOpen = false;   // the advanced section stays open across re-renders

  // Preview of the sharp zone and the borders (src/config/fovea-preview.js): a picture drawn here, squeezed and
  // expanded back as the PC and the headset do for the values chosen, redrawn live while a slider moves.
  const PREVIEW_SIZE = 480;
  let previewMips = null;
  function previewScene() {
    if (previewMips) return previewMips;
    const N = PREVIEW_SIZE, c = document.createElement("canvas");
    c.width = c.height = N;
    const g = c.getContext("2d"), horizon = N * 0.6;
    let seed = 7;
    const rnd = () => (seed = (seed * 16807) % 2147483647) / 2147483647;
    const sky = g.createLinearGradient(0, 0, 0, horizon);
    sky.addColorStop(0, "#10153f"); sky.addColorStop(0.55, "#5a4cb4"); sky.addColorStop(1, "#f29a86");
    g.fillStyle = sky;
    g.fillRect(0, 0, N, horizon);
    g.fillStyle = "#fff";
    for (let i = 0; i < 110; i++) { g.globalAlpha = 0.35 + rnd() * 0.65; g.fillRect(rnd() * N, rnd() * horizon * 0.7, 1, 1); }
    g.globalAlpha = 1;
    g.fillStyle = "#ffd9a8";
    g.beginPath(); g.arc(N * 0.5, horizon, N * 0.1, Math.PI, 0); g.fill();
    for (const [color, base, amp] of [["#3a2d78", 0.5, 0.09], ["#231b52", 0.56, 0.06]]) {
      g.fillStyle = color;
      g.beginPath(); g.moveTo(0, horizon);
      for (let x = 0; x <= N; x += 8) g.lineTo(x, N * base - Math.abs(Math.sin(x * 0.031 + base * 9) + 0.6 * Math.sin(x * 0.083)) * N * amp);
      g.lineTo(N, horizon); g.fill();
    }
    g.fillStyle = "#0d0f28";
    g.fillRect(0, horizon, N, N - horizon);
    g.strokeStyle = "#7c95ff"; g.lineWidth = 1;
    for (let i = -24; i <= 24; i++) { g.beginPath(); g.moveTo(N / 2, horizon); g.lineTo(N / 2 + i * N * 0.09, N); g.stroke(); }
    for (let z = 1; z < 30; z++) { const y = horizon + (N - horizon) / (z * 0.45); if (y < N) { g.beginPath(); g.moveTo(0, y + 0.5); g.lineTo(N, y + 0.5); g.stroke(); } }
    // Signs with small writing, in the middle and towards the edges: where the blur shows first.
    const u = N / 320;   // the signs drawn for a 320 px picture, scaled
    g.font = "600 " + 9 * u + "px Segoe UI, sans-serif"; g.textAlign = "center"; g.textBaseline = "middle";
    for (const [x, y] of [[0.5, 0.5], [0.14, 0.3], [0.86, 0.3], [0.2, 0.8], [0.8, 0.8]]) {
      g.fillStyle = "rgba(255,255,255,.92)"; g.fillRect(N * x - 30 * u, N * y - 11 * u, 60 * u, 22 * u);
      g.fillStyle = "#191b2e"; g.fillText("NEWLINK", N * x, N * y - 3 * u); g.fillText("VR 2208", N * x, N * y + 6 * u);
    }
    previewMips = window.NewLinkFoveaPreview.mips(Float32Array.from(g.getImageData(0, 0, N, N).data), N);
    return previewMips;
  }
  function foveaPreview(cur, render) {
    const FP = window.NewLinkFoveaPreview;
    const canvas = el("canvas");
    canvas.width = canvas.height = PREVIEW_SIZE;
    canvas.setAttribute("aria-hidden", "true");
    const zone = el("div", "fovea-zone");
    zone.appendChild(el("span", "", t("app.fovea.preview.zone")));
    const box = el("div", "fovea-preview");
    box.append(canvas, zone);
    const legend = el("div", "fovea-legend");
    const wrap = el("div", "fovea-wrap");
    wrap.append(box, legend);
    let values = cur, frame = 0;
    const draw = () => {
      frame = 0;
      const w = FP.fit(sentSize(render, values), render, values.quality, PREVIEW_SIZE);
      canvas.getContext("2d").putImageData(new ImageData(FP.simulate(previewScene(), w), PREVIEW_SIZE, PREVIEW_SIZE), 0, 0);
      const z = w ? w.center * 100 : 100;
      Object.assign(zone.style, { left: (100 - z) / 2 + "%", top: (100 - z) / 2 + "%", width: z + "%", height: z + "%" });
      // Rounded so that the outline meets the zone (oval_warp.h) on its diagonals too: a circle, squarer when large.
      zone.style.borderRadius = w ? 50 * (1 - Math.sqrt(1 - Math.sqrt(1 - w.center ** 2)) / w.center) / (1 - Math.SQRT1_2) + "%" : "";
      legend.textContent = t("app.fovea.preview.legend", { quality: values.quality });
    };
    const update = (v) => { values = Object.assign({}, values, v); if (!frame) frame = requestAnimationFrame(draw); };
    update({});
    return { row: row(t("app.fovea.preview"), t("app.fovea.preview.desc"), wrap, { stack: true }), update };
  }

  // The foveated encoder: what is sent, its two sliders and the ring that shows the sharp part.
  const gazeSize = (render) => window.NewLinkFoveaPreview.inset(render, Number(get("game.foveaZone")) || 30, Number(get("game.foveaOutside")) || 40) ||
    { width: render, height: render };
  function gazeRows() {
    const render = RENDER_WIDTH[get("game.resolution")] || RENDER_WIDTH.hd, sent = gazeSize(render);
    return [
      row(t("app.fovea.sent"), t("app.fovea.sent.desc", { render }), el("span", "value-out", sent.width + " × " + sent.height + " px")),
      slider("game.foveaZone", 15, 60, 5, (v) => v + " %", t("app.streaming.foveaZone"), t("app.streaming.foveaZone.desc"), { fallback: 30, rerender: true }),
      slider("game.foveaOutside", 20, 70, 5, (v) => v + " %", t("app.streaming.foveaOutside"), t("app.streaming.foveaOutside.desc"), { fallback: 40, rerender: true }),
      toggle("game.foveaShow", t("app.streaming.foveaShow"), t("app.streaming.foveaShow.desc")),
    ];
  }

  function foveaRows() {
    const { preset, size, quality } = zoneValues(), cur = { size, quality };
    const [presetKey, sizeKey, qualityKey] = ["game.edgePreset", "game.edgeSize", "game.edgeQuality"];
    const asCustom = (change) => apply(Object.assign({ [presetKey]: "custom", [sizeKey]: cur.size, [qualityKey]: cur.quality }, change));
    const render = RENDER_WIDTH[get("game.resolution")] || RENDER_WIDTH.hd;
    const sent = sentSize(render, cur);
    const sentRow = row(t("app.fovea.sent"), t("app.fovea.sent.desc", { render }), el("span", "value-out", sent + " × " + sent + " px"));
    const pick = row(t("app.streaming.foveaPreset"), t("app.streaming.foveaPreset.desc"), segmented(presetKey, Object.keys(EDGE_PRESETS).concat("custom").map((v) => ({ v, label: t("app.fovea." + v) })),
    (v) => (v === "custom" && get(sizeKey) == null
      ? asCustom({})   // first time: from what is used now
      : apply({ [presetKey]: v })), preset), { stack: true });   // custom again: the user's own values
    const toggleBtn = el("button", "btn subtle", t(foveaAdvancedOpen ? "app.fovea.advanced.hide" : "app.fovea.advanced.show"));
    toggleBtn.type = "button";
    toggleBtn.setAttribute("aria-expanded", String(foveaAdvancedOpen));
    const adv = row(t("app.fovea.advanced"), t("app.fovea.advanced.desc"), toggleBtn);
    // A slider moved in a preset: the preset's values, with this change, become the custom mode.
    const change = (key) => (v) => asCustom({ [key]: v });
    const preview = foveaPreview(cur, render);
    const sliders = [
      slider(sizeKey, 25, 85, 5, (v) => v + " %", t("app.streaming.foveaSize"), t("app.streaming.edgeSize.desc"),
        { value: cur.size, onChange: change(sizeKey), onInput: (v) => preview.update({ size: v }) }),
      slider(qualityKey, 10, 70, 5, (v) => v + " %", t("app.streaming.foveaQuality"), t("app.streaming.foveaQuality.desc"),
        { value: cur.quality, onChange: change(qualityKey), onInput: (v) => preview.update({ quality: v }) }),
    ];
    sliders.forEach((s) => { s.style.display = foveaAdvancedOpen ? "" : "none"; });
    toggleBtn.addEventListener("click", () => {
      foveaAdvancedOpen = !foveaAdvancedOpen;
      sliders.forEach((s) => { s.style.display = foveaAdvancedOpen ? "" : "none"; });
      toggleBtn.textContent = t(foveaAdvancedOpen ? "app.fovea.advanced.hide" : "app.fovea.advanced.show");
      toggleBtn.setAttribute("aria-expanded", String(foveaAdvancedOpen));
    });
    return [pick, sentRow, adv, ...sliders, preview.row];
  }

  // ------------------------------------------------------------ settings tabs
  const RES = [["smooth", 1728], ["sd", 1920], ["hd", 2208], ["ultra", 2592], ["uhd", 3120], ["uhdplus", 3480]];

  // The display's refresh rate, among those the headset reported (none reported: nothing to choose from).
  function rateRow() {
    const rates = offeredRates();
    if (rates.length < 2) return null;
    const cur = chosenRate();
    const dd = dropdown(rates.map((hz) => ({ v: String(hz), label: hz + " Hz" })), String(cur), t("app.streaming.rate"));
    dd.addEventListener("change", () => apply({ "engine.refreshRate": Number(dd.value) }));
    return row(t("app.streaming.rate"), t("app.streaming.rate.desc") + (cur > DEFAULT_RATE ? " " + t("app.streaming.rate.cost") : "")
      + (cur > 120 ? " " + t("app.streaming.rate.high") : ""), dd);
  }

  function renderStreaming(panel, part = "streaming") {
    const res = get("game.resolution") || "hd";
    const bkey = "game.bitrate." + res;
    const badge = (v) => (v > 200 ? t("app.streaming.bitrate.badgeHigh") : v > 150 ? t("app.streaming.bitrate.badge") : "");
    const bitrateRow = slider(bkey, 10, 300, 5, (v) => v + " Mb/s", t("app.streaming.bitrate"), t("app.streaming.bitrate.desc"), {
      badge: badge(Number(get(bkey)) || 0),
      onInput: (v) => { const b = bitrateRow.querySelector(".badge"); const txt = badge(v); if (b) { b.textContent = txt; b.hidden = !txt; } },
    });
    if (!bitrateRow.querySelector(".badge")) { const b = el("span", "badge"); b.hidden = true; bitrateRow.querySelector(".title").appendChild(b); }
    // NewLink's headset app reports what the headset can do (HeadsetCapabilities): options it cannot do are left out.
    // Before it has reported (never connected with the app), they stay, marked as not verified on this headset.
    const caps = viewedCaps();
    const left = [];
    const needs = (feature, label, r) => {
      if (!r) return r;
      if (!caps) { const b = el("span", "badge", t("app.profiles.unverified")); [].concat(r).forEach((x) => { const ti = x.querySelector(".title"); if (ti) ti.appendChild(b.cloneNode(true)); }); return r; }
      if ((caps.features || []).includes(feature)) return r;
      left.push(label);
      return Array.isArray(r) ? [] : null;
    };
    let codecs = [{ v: "hevc", label: "HEVC", c: "hevc" }, { v: "avc", label: "H.264", c: "h264" }];
    if (caps && caps.codecs && caps.codecs.length) {
      const can = codecs.filter((o) => caps.codecs.includes(o.c));
      if (can.length) codecs = can;
    }
    // The picture as encoded and sent (stream rows, streaming tab) and what is done to it (picture rows, video tab).
    const streamRows = [
      select("game.resolution", RES.map(([id, w]) => ({ v: id, label: t("app.res." + id) + " · " + w + " px" + perfOptionNote(w) })), t("app.streaming.resolution"), t("app.streaming.resolution.desc")),
      rateRow(),
      perfWarningRow(),
      bitrateRow,
      (() => {
        const r = toggle("game.adaptiveBitrate", t("app.streaming.adaptiveBitrate"), t("app.streaming.adaptiveBitrate.desc"));
        r.querySelector("input").checked = get("game.adaptiveBitrate") !== false;   // on unless turned off
        return r;
      })(),
      row(t("app.streaming.videoProtocol"), t("app.streaming.videoProtocol.desc"),
        segmented("game.videoProtocol", [{ v: "tcp", label: "TCP" }, { v: "udp", label: "UDP" }], undefined, get("game.videoProtocol") || "tcp")),
      (() => {
        const r = toggle("game.frameSync", t("app.streaming.frameSync"), t("app.streaming.frameSync.desc"));
        r.querySelector("input").checked = get("game.frameSync") !== false;   // on unless turned off
        return r;
      })(),
      // Only for headsets that report it: a Snapdragon that measures motion.
      caps && (caps.features || []).includes("spaceWarp") ? (() => {
        const r = toggle("game.spaceWarp", t("app.streaming.spaceWarp"), t("app.streaming.spaceWarp.desc"));
        r.querySelector(".title").appendChild(el("span", "badge", t("app.streaming.spaceWarp.badge")));
        return r;
      })() : null,
      row(t("app.streaming.videoBuffer"), t("app.streaming.videoBuffer.desc"),
        segmented("game.videoBuffer", ["1", "2", "3"].map((n) => ({ v: n, label: t("app.streaming.videoBuffer." + n) })), undefined, get("game.videoBuffer") || "1")),
      row(t("app.streaming.codec"), t("app.streaming.codec.desc"), segmented("game.codec", codecs)),
      // HEVC only: Main10, on unless turned off (engine.js newlinkStreamSettings).
      get("game.codec") === "avc" ? null : (() => {
        const r = toggle("game.tenBit", t("app.streaming.tenBit"), t("app.streaming.tenBit.desc"));
        r.querySelector("input").checked = get("game.tenBit") !== false;
        return r;
      })(),
      // Both send part of the picture smaller: edge compression its rim (foveaRows), the foveated encoder all that the
      // eyes do not look at (headsets with eye tracking), in place of edge compression.
      needs("eyeGaze", t("app.streaming.foveated"), toggle("game.foveated", t("app.streaming.foveated"), t("app.streaming.foveated.desc"))),
      ...(get("game.foveated") ? gazeRows() : [
        needs("edgeWarp", t("app.streaming.edges"), toggle("game.edgeCompression", t("app.streaming.edges"), t("app.streaming.edges.desc"))),
        ...(get("game.edgeCompression") ? foveaRows() : [])]),
    ];
    const streamLeft = left.length;
    // PICO's compositor super resolution (headset app 0.1.49+): NGSR, GSR or off, each with what it brings and costs.
    const srMode = ["ngsr", "gsr", "off"].includes(get("game.superResolutionMode")) ? get("game.superResolutionMode") : "ngsr";
    const pictureRows = [
      needs("superResolution", t("app.streaming.superRes"), (() => {
        // A list: the full names do not fit side by side.
        const dd = dropdown(["ngsr", "gsr", "off"].map((v) => ({ v, label: t("app.superRes." + v) })), srMode, t("app.streaming.superRes"));
        dd.addEventListener("change", () => apply({ "game.superResolutionMode": dd.value }));
        return row(t("app.streaming.superRes"), t("app.streaming.superRes.desc") + " " + t("app.superRes." + srMode + ".desc"), dd, { stack: true });
      })()),
      needs("sharpen", t("app.streaming.sharpen"), slider("game.sharpenRate", 0, 100, 5, (v) => (v > 0 ? v + " %" : t("app.streaming.sharpen.off")), t("app.streaming.sharpen"), t("app.streaming.sharpen.newlink.desc"))),
      needs("colorModes", t("app.streaming.color"), row(t("app.streaming.color"), t("app.streaming.color.desc"), segmented("game.colorMode", [
        { v: "default", label: t("app.color.natural") }, { v: "rec2020", label: t("app.color.vivid") }, { v: "hsv1_4", label: t("app.color.saturated") }]))),
      get("game.colorMode") === "hsv1_4" ? needs("saturation", t("app.streaming.saturation"),
        slider("game.saturation", 100, 200, 5, (v) => v + " %", t("app.streaming.saturation"), t("app.streaming.saturation.desc"), { fallback: 140 })) : null,
    ];
    const leftNote = (labels) => (labels.length ? el("p", "note", t("app.profiles.leftOut", { options: labels.join(", "), name: headsetLabel(entryOf(profs().viewed)) })) : null);
    const banner = !caps ? el("p", "banner", t("app.profiles.unverified.banner")) : null;
    if (part === "video") {
      const rows = pictureRows.filter(Boolean);
      panel.append(...[
        banner,
        group(t("app.video.title"), rows.length ? rows : [row(t("app.video.none"), t("app.video.none.desc"))]),
        rows.length ? el("p", "note", t("app.video.note")) : null,
        leftNote(left.slice(streamLeft)),
        resetButton(t("app.reset.game"), GAME_DEFAULTS),
      ].filter(Boolean));
      return;
    }
    panel.append(...[
      banner,
      group(t("app.streaming.stream"), streamRows),
      el("p", "note", t("app.engine.restartNote")),
      leftNote(left.slice(0, streamLeft)),
      resetButton(t("app.reset.game"), GAME_DEFAULTS),
    ].filter(Boolean));
  }

  // Which PC sound goes to the headset (audio.source, engine.js audioDevice): automatic, the outputs
  // picked by hand (names separated by "|", mixed by the driver), or off; and what the driver sends right now.
  function sourceRows() {
    const a = state.audio || {};
    const src = get("audio.source") || "auto";
    const mode = src === "auto" || src === "off" ? src : "pick";
    const picked = mode === "pick" ? src.split("|").filter(Boolean) : [];
    const rows = [select("audio.source", [
      { v: "auto", label: t("app.audio.source.auto") },
      { v: "pick", label: t("app.audio.source.pick") },
      { v: "off", label: t("app.audio.source.off") },
    ], t("app.audio.source"), t(mode === "auto" ? "app.audio.source.auto.desc" : "app.audio.source.desc"), (v) => {
      if (v !== "pick") return apply({ "audio.source": v });
      // Starts from what is sent now, else the first output.
      const start = (a.capturing || []).length ? a.capturing : (a.outputs || []).slice(0, 1);
      if (start.length) apply({ "audio.source": start.join("|") });
    })];
    rows[0].querySelector(".dd").value = mode;
    if (mode === "pick") {
      const names = (a.outputs || []).concat(picked.filter((n) => !(a.outputs || []).includes(n)));
      // Like the headset list: "Speakers (USB Audio)" shows Speakers, with the device on a second line.
      const option = (n) => { const m = /^(.*?) \((.+)\)$/.exec(n); return m ? { v: n, label: m[1], sub: m[2] } : { v: n, label: n }; };
      const dd = dropdown(names.map(option), picked, t("app.audio.source.outputs"),
        { count: (k) => t("app.audio.source.count", { n: k }) });
      dd.addEventListener("change", () => apply({ "audio.source": dd.value.join("|") }));
      rows.push(row(t("app.audio.source.outputs"), t("app.audio.source.pick.desc"), dd));
      // The microphone leaves an output picked here (ChooseMicDevice, stream/src/audio.cpp), or the user would hear themselves.
      const mic = get("engine.micAuto") !== false ? a.cable : get("engine.micDevice");
      const both = picked.find((n) => mic && n.includes(mic));
      if (both) rows.push(row(t("app.audio.source.isMic"), t("app.audio.source.isMic.desc", { name: both })));
    }
    if (mode !== "off") {
      const now = a.capturing || [];
      rows.push(row(t("app.audio.source.now"), now.length ? now.join(", ") : t("app.audio.source.idle")));
    }
    return rows;
  }

  // Audio tab: the PC sound sent to the headset and the headset microphone played to Windows, both
  // with a volume set on the PC and applied at once (engine.js newlinkAudioSettings, StreamServer::ApplyLive).
  function renderNewLinkAudio(panel) {
    const caps = viewedCaps();
    const can = (f) => !caps || (caps.features || []).includes(f);
    const pct = (v) => v + " %";
    // No microphone on the PC (no virtual cable found, or turned off by hand): its volume does nothing.
    const auto = get("engine.micAuto") !== false;
    const micOff = auto ? !(state.audio || {}).cable && !((state.audio || {}).cableDisabled && get("engine.cableOnDemand") !== false) : (get("engine.micDevice") || "off") === "off";
    const micVol = slider("audio.micVolume", 0, 200, 5, pct, t("app.audio.micVolume"), t("app.audio.micVolume.desc"), { fallback: 100 });
    if (micOff) { micVol.style.opacity = ".45"; micVol.style.pointerEvents = "none"; }
    panel.append(...[
      group(t("app.audio.headset.title"), can("audioOut")
        ? [...sourceRows(), slider("audio.headsetVolume", 0, 100, 5, pct, t("app.audio.headsetVolume"), t(can("audioSettings") ? "app.audio.headsetVolume.synced" : "app.audio.headsetVolume.desc"), { fallback: 100 })]
        : [row(t("app.audio.headsetVolume"), t("app.audio.unsupported"))]),
      group(t("app.audio.mic.title"), can("microphone") ? [
        // Shared with the microphone button of the headset's game menu (headset app 0.1.49+).
        (() => {
          const r = toggle("audio.micEnabled", t("app.audio.micEnabled"), t(can("audioSettings") ? "app.audio.micEnabled.desc" : "app.audio.micEnabled.pcOnly"));
          r.querySelector("input").checked = get("audio.micEnabled") !== false;   // on unless turned off
          return r;
        })(),
        ...micRows(),
        micVol,
        toggle("audio.micDenoise", t("app.audio.denoise"), t("app.audio.denoise.newlink.desc")),
        (() => {
          const r = toggle("audio.micBoostFix", t("app.audio.boostFix"), t("app.audio.boostFix.desc"));
          r.querySelector("input").checked = get("audio.micBoostFix") !== false;   // on unless turned off
          return r;
        })(),
      ] :[row(t("app.engine.mic"), t("app.audio.unsupported"))]),
      el("p", "note", t("app.audio.newlink.note")),
      resetButton(t("app.reset.audio"), { "audio.source": "auto", "audio.headsetVolume": 100, "audio.micVolume": 100, "audio.micDenoise": true, "audio.micEnabled": true, "audio.micBoostFix": true }),
    ].filter(Boolean));
  }

  let lastUpdate = null;

  // Face tracking modes (driver setting faceTracking): what goes to VRCFaceTracking. 1 and 4 are PICO Connect's values.
  const FACE_MODES = [{ v: 0, id: "off" }, { v: 2, id: "eyes" }, { v: 1, id: "face" }, { v: 4, id: "both" }];

  function renderTrackingList(box) {
    box.innerHTML = "";
    const reports = (f) => ((viewedCaps() || {}).features || []).includes(f);   // only on headsets known to have it
    const capsense = ((viewedCaps() || {}).features || []).includes("capsense");   // Quest: real fingers around the controllers
    const mdl = model();
    // The chosen mode is sent as is: the model comes from the name the headset reports, and a headset with face
    // sensors may report a plain "PICO 4", so a model without sensors only gets a note, never locked settings.
    const mode = Number(get("lab.faceTrackingMode")) || 0;
    const faceRow = row(t("app.tracking.face.mode"), "", null, { stack: true });
    faceRow.appendChild(segmented("lab.faceTrackingMode", FACE_MODES.map((m) => ({ v: m.v, label: t("app.tracking.face." + m.id) })), null, mode));
    const cur = FACE_MODES.find((m) => m.v === mode);
    faceRow.appendChild(el("div", "option-desc", cur ? t("app.tracking.face." + cur.id + ".desc") : ""));
    // NewLink's VRCFaceTracking module tells VRCFaceTracking what it provides (eyes, expressions) when it loads.
    // The driver applies the mode at once, also during a game (StreamServer::ApplyLive).
    faceRow.appendChild(el("div", "option-desc", t("app.tracking.face.restart")));
    const faceGroup = group(t("app.tracking.face.title"), [faceRow, vrcftRow()]);
    if (!mdl.faceTracking && !mdl.eyeTracking) {
      faceGroup.querySelector(".list").prepend(el("div", "row unsupported-note", t("app.tracking.face.unsupported", { model: mdl.name || "" })));
    }
    box.append(...[
      faceGroup,
      group(t("app.tracking.hands.title"), [
        (() => {
          const r = toggle("game.handTracking", t("app.tracking.hands"), t("app.tracking.hands.newlink.desc"));
          r.querySelector("input").checked = get("game.handTracking") !== false;   // on unless turned off
          return r;
        })(),
        // Smoothing of the tracked hands against tremor (HandSmoother in the driver), applied at once.
        get("game.handTracking") !== false
          ? slider("game.handSmoothing", 0, 100, 5, (v) => v + " %", t("app.tracking.hands.smoothing"), t("app.tracking.hands.smoothing.desc"), { fallback: 30 })
          : null,
        get("game.handTracking") !== false ? (() => {
          const r = toggle("game.handSeparateRing", t("app.tracking.hands.ring"), t("app.tracking.hands.ring.desc"));
          r.querySelector("input").checked = get("game.handSeparateRing") !== false;   // on unless turned off
          return r;
        })() : null,
        // Added to the automatic prediction, applied at once (PredictController, stream/desktop/headset_feedback.h).
        slider("game.controllerPrediction", -50, 50, 5, (v) => (v > 0 ? "+" : "") + v + " ms", t("app.tracking.controllers.prediction"), t("app.tracking.controllers.prediction.desc"), { fallback: 0 }),
        toggle("game.controllerSkeleton", t("app.tracking.controllers.fingers"), t(capsense ? "app.tracking.controllers.fingers.quest.desc" : "app.tracking.controllers.fingers.desc")),
        get("game.handTracking") !== false && reports("fastMotion") ? toggle("game.handFastMotion", t("app.tracking.hands.fast"), t("app.tracking.hands.fast.desc")) : null,
        get("game.handTracking") !== false && reports("wideMotion") ? toggle("game.handWideMotion", t("app.tracking.hands.wide"), t("app.tracking.hands.wide.desc")) : null,
        capsense && get("game.controllerSkeleton") ? (() => {
          const r = row(t("app.tracking.controllers.range"), "", null, { stack: true });
          const cur = get("game.controllerFingers") === "controller" ? "controller" : "natural";
          r.appendChild(segmented("game.controllerFingers", ["natural", "controller"].map((v) => ({ v, label: t("app.tracking.controllers.range." + v) })), null, cur));
          r.appendChild(el("div", "option-desc", t("app.tracking.controllers.range." + cur + ".desc")));
          return r;
        })() : null,
      ]),
    ].filter(Boolean));
    const note = el("p", "note", t("app.tracking.newlink.note"));
    box.appendChild(note);
  }

  // NewLink's VRCFaceTracking module (src/service/vrcft.js): it reads the face packets NewLink's driver sends.
  function vrcftRow() {
    const v = state.vrcft || {};
    let desc = t(v.installed ? (v.upToDate ? "app.vrcft.installed" : "app.vrcft.outdated") : "app.vrcft.desc");
    if (v.others && v.others.length) desc += " " + t("app.vrcft.others", { names: v.others.join(", ") });
    let control = null;
    if (v.available && api.installVrcft && !(v.installed && v.upToDate)) {
      control = el("button", "btn subtle", t(v.installed ? "app.vrcft.update" : "app.vrcft.install"));
      control.type = "button";
      control.addEventListener("click", async () => {
        control.disabled = true;
        try {
          const r = await api.installVrcft();
          if (r && r.vrcft) state.vrcft = r.vrcft;
          toast(t(r && r.ok ? "app.vrcft.done" : r && r.reason === "in-use" ? "app.vrcft.inUse" : "app.toast.notYet"));
        } catch (e) { toast(t("app.toast.error", { msg: e.message || e })); }
        renderSettings();
      });
    }
    return row(t("app.vrcft.title"), desc, control);
  }

  // Skeleton points, positions on the 200 x 400 figure. Pairs are switched together.
  const BODY = {
    // Straight legs 48 apart: neighbouring points stay clear of each other, glow included (index.html draws the limbs).
    shoulders: [[60, 96], [140, 96]], chest: [[100, 128]], elbows: [[46, 150], [154, 150]], waist: [[100, 168]],
    wrists: [[38, 204], [162, 204]], hips: [[76, 200], [124, 200]], knees: [[76, 278], [124, 278]], ankles: [[76, 356], [124, 356]],
  };
  const QUICK = { legs: ["waist", "knees", "ankles"], full: Object.keys(BODY), none: [] };

  function renderBody() {
    // PICO Motion Trackers pair only with PICO headsets, and a Quest reports Meta's body tracking: the card is hidden
    // for a headset known to have neither (an unknown headset keeps it).
    const mdl = model(), features = (viewedCaps() || {}).features || [];
    const meta = features.includes("bodyTrackingMeta");
    const supported = mdl.motionTrackers || meta;
    document.querySelector(".body-card").hidden = !supported;
    if (!supported) return;
    const title = t(meta ? "app.tracking.body.meta.title" : "app.tracking.body.title");
    $("bodyTitle").textContent = title;
    $("bodySwitch").setAttribute("aria-label", title);
    const on = !!get("lab.bodyTracking");
    $("bodySwitch").checked = on;
    $("bodyWrap").classList.toggle("off", !on);
    for (const b of document.querySelectorAll("#bodyQuick button")) b.disabled = !on;
    const pts = $("points");
    pts.innerHTML = "";
    for (const [name, spots] of Object.entries(BODY)) {
      const active = !!get("bodyPoints." + name);
      for (const [x, y] of spots) {
        const p = el("button", "point" + (active ? " on" : ""));
        p.type = "button";
        p.style.left = (x / 2) + "%"; p.style.top = (y / 4) + "%";
        p.title = t("app.body." + name);
        p.setAttribute("aria-label", t("app.body." + name));
        p.setAttribute("aria-pressed", String(active));
        p.addEventListener("click", () => apply({ ["bodyPoints." + name]: !active }));
        pts.appendChild(p);
      }
    }
    const active = Object.keys(BODY).filter((n) => get("bodyPoints." + n));
    for (const b of document.querySelectorAll("#bodyQuick button")) {
      const want = QUICK[b.dataset.quick];
      b.classList.toggle("on", want.length === active.length && want.every((n) => active.includes(n)));
    }
    // The trackers are paired and calibrated in the headset (PICO's Motion Tracker app); the headset sends the skeleton.
    const st = $("trackerState");
    st.textContent = "";
    // Only the Quest 3 and 3S follow the upper body with their cameras; an older one may still report the setting.
    const insideOut = features.includes("bodyTrackingInsideOut") && !["quest1", "quest2", "questpro"].includes(mdl.id);
    st.append(document.createTextNode(t(!meta ? "app.tracking.body.newlink"
      : insideOut ? "app.tracking.body.meta.insideOut" : "app.tracking.body.meta.estimated")));
    st.appendChild(el("br"));
    st.append(document.createTextNode(active.length ? active.map((a) => t("app.body." + a)).join(" · ") : t("app.tracking.body.nopoints")));
  }

  // The window's theme (kept in this window's storage), in Settings, General and in the getting-started guide.
  const THEMES = ["auto", "light", "dark", "aurora", "sunset"];
  function themeChoices(onPick) {
    const theme = store.get("theme", "light");
    const seg = el("div", "segmented");
    for (const v of THEMES) {
      const b = el("button", v === theme ? "on" : "", t("app.general.theme." + v));
      b.type = "button";
      b.addEventListener("click", () => { store.set("theme", v); applyTheme(); renderAll(); if (onPick) onPick(v); });
      seg.appendChild(b);
    }
    return seg;
  }
  // Start NewLink with Windows (main.js, start-with-windows): an entry in Windows' startup apps, not in settings.json.
  function startupSwitch() {
    const label = el("label", "switch");
    const input = el("input");
    input.type = "checkbox";
    input.checked = !!(state.app && state.app.startWithWindows);
    input.disabled = !api.setStartWithWindows;
    input.setAttribute("aria-label", t("app.general.startup"));
    input.addEventListener("change", async () => {
      const want = input.checked;
      input.disabled = true;
      let r;
      try { r = await api.setStartWithWindows(want); } catch (e) { r = { ok: false, enabled: !want, message: e.message || String(e) }; }
      state.app = Object.assign({}, state.app, { startWithWindows: !!(r && r.enabled) });
      input.checked = state.app.startWithWindows;
      input.disabled = false;
      toast(r && r.ok ? t(want ? "app.general.startup.on" : "app.general.startup.off") : t("app.general.startup.failed"));
    });
    label.append(input, el("span"));
    return label;
  }

  // Home: how the headset reaches this PC, automatic or one way only. The headset keeps the choice (its own screen has
  // the same one), so it only changes here while it is connected.
  function renderLinkMode(h) {
    const box = $("linkMode"), key = [h.linkMode, h.connection, !!h.live, lang].join();
    if (box.dataset.key === key) return;
    box.dataset.key = key;
    box.innerHTML = "";
    if (h.live && !h.linkMode) return;   // an older headset app
    const names = { auto: "app.link.auto", usb: "app.home.link.cable", hotspot: "app.home.link.hotspot", wifi: "app.link.wifi", internet: "app.link.internet" };
    const pick = segmented("", Object.keys(names).map((v) => ({ v, label: t(names[v]), disabled: !h.live, title: t("app.link.offline") })), async (v) => {
      if (v === h.linkMode) return;
      if (v !== "auto" && v !== (h.connection || "wifi") && !(await ask(t("app.link.confirm", { link: t(names[v]) })))) return;
      if (!(await api.setLinkMode(v))) toast(t("app.link.offline"));
    }, h.linkMode || "");
    const now = !h.live ? t("app.link.offline") : t("app.link.now", { link: t(names[h.connection || "wifi"]) });
    box.appendChild(group("", [row(t("app.link.title"), now, pick, { stack: true })]));
  }

  // The PC's own Wi-Fi for the headset (src/service/hotspot.js): the name and password to enter in the headset.
  function hotspotRows() {
    const st = (state.headset || {}).hotspot;
    const rows = [toggle("hotspot.enabled", t("app.hotspot.enable"), t("app.hotspot.enable.desc"))];
    if (!get("hotspot.enabled")) return rows;
    const on = st && st.state === "on";
    rows.push(row(t("app.hotspot.state"), t("app.hotspot.state." + ((st && st.state) || "starting"))));
    if (on) {
      rows.push(row(t("app.hotspot.name"), "", el("b", "", st.ssid)), row(t("app.hotspot.password"), "", el("b", "", st.password)));
      if (st.viaWifi) rows.push(row(t("app.hotspot.shared"), t("app.hotspot.shared.desc")));
    }
    return rows;
  }

  // Remote access (src/service/remote-link.js): off by default, it opens a port on the home router.
  function remoteRows() {
    const st = (state.headset || {}).remote;
    const rows = [toggle("remote.enabled", t("app.remote.enable"), t("app.remote.enable.desc"))];
    // Windows Firewall keeps headsets from calling this PC on the networks it calls public, a shared connection first.
    const allow = el("button", "btn subtle", t("app.remote.firewall.allow"));
    allow.type = "button";
    allow.addEventListener("click", async () => {
      allow.disabled = true;
      const r = await Promise.resolve(api.allowFirewall && api.allowFirewall()).catch(() => null);
      allow.disabled = false;
      toast(t(r && r.ok ? "app.remote.firewall.done" : "app.remote.firewall.refused"));
    });
    const firewall = row(t("app.remote.firewall"), t("app.remote.firewall.desc"), allow);
    if (!get("remote.enabled")) {
      if (st && st.state === "lan") rows.push(row(t("app.remote.state"), t("app.remote.state.lan", { address: st.address })), firewall);
      return rows;
    }
    rows.push(row(t("app.remote.state"), t("app.remote.state." + ((st && st.state) || "starting"), { address: (st && st.address) || "" })));
    rows.push(firewall);
    const host = el("input", "text-input");
    host.type = "text"; host.maxLength = 90; host.value = get("remote.host") || ""; host.placeholder = t("app.remote.host.auto");
    host.setAttribute("aria-label", t("app.remote.host"));
    host.addEventListener("change", () => {
      const v = host.value.trim();
      if (v && !/^[A-Za-z0-9.-]+$/.test(v)) { toast(t("app.remote.host.bad")); return; }
      apply({ "remote.host": v });
    });
    rows.push(row(t("app.remote.host"), t("app.remote.host.desc"), host));
    rows.push(row(t("app.remote.mbps"), t("app.remote.mbps.desc"),
      segmented("remote.mbps", [15, 30, 50, 80].map((v) => ({ v, label: v + " Mb/s" })), null, get("remote.mbps") || 30)));
    return rows;
  }

  function renderGeneral(panel) {
    const langRow = select("general.uiLanguage", LANGS.map((l) => ({ v: l, label: (l === lang ? L : names[l] || {})["language.name"] || l })), t("app.general.language"), "", (v) => setLanguage(v));
    langRow.querySelector(".dd").value = lang;
    panel.append(group(t("app.general.title"), [
      langRow,
      row(t("app.general.theme"), "", themeChoices()),
      row(t("app.general.startup"), t("app.general.startup.desc"), startupSwitch()),
      toggle("general.startMinimized", t("app.general.startMinimized"), t("app.general.startMinimized.desc")),
      toggle("general.tray", t("app.general.tray"), t("app.general.tray.desc")),
    ]));
    if (profs().headsets.length) panel.append(group(t("app.known.title"), knownHeadsets()));
    panel.append(group(t("app.hotspot.title"), hotspotRows()), group(t("app.remote.title"), remoteRows()));
    // How NewLink starts SteamVR (src/service/steamvr.js): through Steam (its usual interface) or SteamVR's launcher.
    const launch = get("steamvr.launchMode") === "direct" ? "direct" : "steam";
    const launchRow = row(t("app.steamvr.launch"), "", null, { stack: true });
    launchRow.appendChild(segmented("steamvr.launchMode", [{ v: "steam", label: t("app.steamvr.launch.steam") }, { v: "direct", label: t("app.steamvr.launch.direct") }], null, launch));
    launchRow.appendChild(el("div", "option-desc", t("app.steamvr.launch." + launch + ".desc")));
    // Steam's "SteamVR still open" bug: restart Steam without asking (only when no Steam game is open).
    const steamRows = [launchRow];
    if (launch === "steam") steamRows.push(toggle("steamvr.autoRestartSteam", t("app.steamvr.autoRestart"), t("app.steamvr.autoRestart.desc")));
    panel.append(group(t("app.steamvr.title"), steamRows));
    // Update check: the app asks GitHub for the project's releases (src/update/update.js); nothing is installed.
    const upd = el("button", "btn subtle", t("app.about.checkUpdate"));
    upd.type = "button";
    upd.addEventListener("click", async () => {
      upd.disabled = true; upd.textContent = t("app.about.checking");
      try { lastUpdate = await api.checkUpdate({ includePrereleases: !!get("general.updatePrereleases") }); }
      catch (e) { lastUpdate = { status: "error", error: e.message || String(e) }; }
      renderSettings();
    });
    const report = el("button", "btn subtle", t("app.about.report"));
    report.type = "button";
    report.addEventListener("click", () => api.openExternal("issues"));
    const rows = [
      row(t("app.about.version"), (state.app && state.app.version) || "-", upd),
      toggle("general.updatePrereleases", t("app.about.prereleases"), t("app.about.prereleases.desc")),
    ];
    if (lastUpdate) rows.splice(1, 0, updateRow(lastUpdate));
    rows.push(row(t("app.about.feedback"), t("app.about.feedback.desc"), report));
    const tour = el("button", "btn subtle", t("app.guide.show"));
    tour.type = "button";
    tour.addEventListener("click", openGuide);
    rows.push(row(t("app.guide.open"), t("app.guide.open.desc"), tour));
    panel.append(group(t("app.about.title"), rows));
  }

  function updateRow(r) {
    const l = r.latest || {};
    const text = r.status === "available" ? t("app.about.updateAvailable", { v: l.version }) + (l.prerelease ? " (" + t("app.about.beta") + ")" : "")
      : r.status === "up-to-date" ? t("app.about.upToDate")
      : r.status === "no-release" ? t("app.about.noRelease")
      : t("app.about.error." + (["rate-limited", "timeout", "network"].includes(r.error) ? r.error : "other"));
    const desc = r.status === "available" && l.publishedAt ? t("app.about.published", { date: new Date(l.publishedAt).toLocaleDateString(lang) }) : "";
    let control = null;
    if (r.status === "available" && l.url) {
      control = el("button", "btn primary", t("app.about.openRelease"));
      control.type = "button";
      control.addEventListener("click", () => api.openExternal(l.url));
    }
    const rw = row(text, desc, control);
    rw.classList.add("update-result", r.status);
    return rw;
  }

  // Headset bar above the settings: which headset's profile is shown, its name, and merging or forgetting entries.
  let manageOpen = false;
  async function profileCall(fn, arg, okKey) {
    try {
      const r = await fn(arg);
      if (r && r.profiles) state.profiles = r.profiles;
      if (r && r.settings) state.settings = r.settings;
      if (okKey) toast(t(okKey));
    } catch (e) { toast(t("app.toast.error", { msg: e.message || e })); }
    renderAll();
  }
  function forgetButton(id) {
    const forget = el("button", "btn subtle", t("app.profiles.forget"));
    forget.type = "button";
    forget.disabled = id === profs().active;
    if (forget.disabled) forget.title = t("app.profiles.forget.active");
    forget.addEventListener("click", async () => {
      if (!(await ask(t("app.profiles.forget.confirm", { name: profileLabel(id) })))) return;
      if (id === profs().viewed) manageOpen = false;
      profileCall(api.forgetHeadset, id, "app.profiles.forgotten");
    });
    return forget;
  }
  // Settings, General: every headset this PC knows, in the order of the headset selector.
  function knownHeadsets() {
    const p = profs();
    return p.headsets.map((h, i) => {
      const name = profileLabel(h.id), modelName = modelById(h.modelId) || h.reportedName;
      const ctl = el("div", "control-inner profile-pick");
      if (p.headsets.length > 1) for (const [by, arrow, key] of [[-1, "\u2191", "app.known.up"], [1, "\u2193", "app.known.down"]]) {
        const b = el("button", "btn subtle", arrow);
        b.type = "button";
        b.dataset.move = h.id + by;
        b.title = t(key, { name });
        b.setAttribute("aria-label", b.title);
        b.disabled = !p.headsets[i + by];
        b.addEventListener("click", async () => {
          await profileCall(api.moveHeadset, { id: h.id, by });
          // The list was drawn again: the keyboard stays on this headset.
          const next = [by, -by].map((d) => document.querySelector(`[data-move="${h.id + d}"]:not(:disabled)`)).find(Boolean);
          if (next) next.focus();
        });
        ctl.append(b);
      }
      const forget = forgetButton(h.id);
      forget.setAttribute("aria-label", t("app.profiles.forget") + " · " + name);
      ctl.append(forget);
      return row(name, [h.customName && modelName, t(h.id === p.connected ? "app.profiles.connected" : "app.known.offline"),
        h.pairedSince ? t("app.known.paired", { date: new Date(h.pairedSince).toLocaleDateString(lang) }) : t("app.known.unpaired"),
      ].filter(Boolean).join(" · "), ctl);
    });
  }
  function renderProfileBar() {
    const bar = $("profileBar");
    bar.innerHTML = "";
    const p = profs();
    if (!api.viewProfile) return;
    const ids = p.headsets.map((h) => h.id);
    if (p.hasDefault) ids.unshift("default");
    const label = (id) => profileLabel(id) + (id === p.connected ? " · " + t("app.profiles.connected") : "");
    // Headset name on the first line; how it connects (and whether it is connected now) on the second.
    const option = (id) => { const [name, ...rest] = label(id).split(" · "); return { v: id, label: name, sub: rest.join(" · ") }; };
    const pick = dropdown(ids.map(option), p.viewed, t("app.profiles.title"));
    pick.addEventListener("change", () => profileCall(api.viewProfile, pick.value));
    const manage = el("button", "btn subtle", t(manageOpen ? "app.profiles.manage.close" : "app.profiles.manage"));
    manage.type = "button";
    manage.disabled = !entryOf(p.viewed);
    manage.addEventListener("click", () => { manageOpen = !manageOpen; renderProfileBar(); });
    const ctl = el("div", "control-inner profile-pick");
    ctl.append(pick, manage);
    const rows = [row(t("app.profiles.title"), t("app.profiles.desc"), ctl)];
    const e = entryOf(p.viewed);
    if (manageOpen && e) {
      // Name the user gives this headset (two identical models can then be told apart).
      const name = el("input", "text-input");
      name.type = "text"; name.maxLength = 40; name.value = e.customName || "";
      name.placeholder = modelById(e.modelId) || e.reportedName || "";
      name.setAttribute("aria-label", t("app.profiles.rename"));
      const save = el("button", "btn subtle", t("app.profiles.rename.save"));
      save.type = "button";
      const doSave = () => profileCall(api.renameHeadset, { id: e.id, name: name.value }, "app.profiles.renamed");
      save.addEventListener("click", doSave);
      name.addEventListener("keydown", (ev) => { if (ev.key === "Enter") doSave(); });
      const nameCtl = el("div", "control-inner profile-pick"); nameCtl.append(name, save);
      rows.push(row(t("app.profiles.rename"), e.reportedName ? t("app.profiles.reported", { name: e.reportedName }) : "", nameCtl));
      // One headset seen by an older NewLink version and by NewLink's app has two entries: merge them into this one.
      // Only one of the same model, or whose model NewLink does not know.
      const others = p.headsets.filter((h) => h.id !== e.id && (h.modelId === e.modelId || [h.modelId, e.modelId].includes("unknown")));
      if (others.length) {
        const from = dropdown(others.map((h) => option(h.id)), others[0].id, t("app.profiles.merge"));
        const same = others.find((h) => h.modelId === e.modelId && (h.via || []).join() !== (e.via || []).join());
        if (same) from.value = same.id;
        const go = el("button", "btn subtle", t("app.profiles.merge.do"));
        go.type = "button";
        go.addEventListener("click", async () => {
          if (!(await ask(t("app.profiles.merge.confirm", { from: label(from.value), into: label(e.id) })))) return;
          profileCall(api.mergeHeadsets, { from: from.value, into: e.id }, "app.profiles.merged");
        });
        const mergeCtl = el("div", "control-inner profile-pick"); mergeCtl.append(from, go);
        rows.push(row(t("app.profiles.merge"), t("app.profiles.merge.desc"), mergeCtl));
      }
      // Pairing: the headset connects by itself until it is forgotten here; then it shows a code again.
      const unpair = el("button", "btn subtle", t("app.profiles.unpair"));
      unpair.type = "button";
      unpair.disabled = !e.pairedSince || !api.unpairHeadset;
      unpair.addEventListener("click", async () => {
        if (!(await ask(t("app.profiles.unpair.confirm", { name: label(e.id) })))) return;
        profileCall(api.unpairHeadset, e.id, "app.profiles.unpaired");
      });
      rows.push(row(t("app.profiles.pairing"), e.pairedSince
        ? t("app.profiles.pairing.yes", { date: new Date(e.pairedSince).toLocaleDateString(lang) })
        : t("app.profiles.pairing.no"), unpair));
      rows.push(row(t("app.profiles.forget.title"), t("app.profiles.forget.desc"), forgetButton(e.id)));
    }
    bar.appendChild(group("", rows));
    // Non-blocking: the session goes on with the connected headset's own settings.
    if (viewingOther()) {
      const b = el("div", "banner");
      b.appendChild(el("span", "", t("app.profiles.otherBanner", { viewed: profileLabel(p.viewed), connected: profileLabel(p.connected) })));
      const back = el("button", "btn subtle", t("app.profiles.showConnected"));
      back.type = "button";
      back.addEventListener("click", () => profileCall(api.viewProfile, p.connected));
      b.appendChild(back);
      bar.appendChild(b);
    }
  }

  function renderSettings() {
    renderProfileBar();
    if (!document.querySelector(`#settingsTabs button[data-tab="${tab}"]`)) tab = "streaming";
    for (const b of document.querySelectorAll("#settingsTabs button")) b.classList.toggle("on", b.dataset.tab === tab);
    for (const p of document.querySelectorAll(".panel")) p.hidden = p.dataset.tab !== tab;
    const panel = document.querySelector(`.panel[data-tab="${tab}"]`);
    if (tab === "tracking") { renderTrackingList($("trackingList")); renderBody(); return; }
    panel.innerHTML = "";
    if (tab === "streaming") renderStreaming(panel);
    if (tab === "video") renderStreaming(panel, "video");
    if (tab === "audio") renderNewLinkAudio(panel);
    if (tab === "general") renderGeneral(panel);
    if (tab === "performance") renderPerformance(panel);
    if (tab === "diagnostics") renderDiagnostics(panel);
  }

  // ------------------------------------------------------------ diagnostics
  // A read-only check of this PC (src/service/diagnostics.js): SteamVR and NewLink's driver, GPU and encoder, network,
  // and software known to get in the way. Findings the user chose to ignore are kept in this window's storage.
  let diag = null, diagBusy = false;
  async function runDiagnostics() {
    if (diagBusy) return;
    diagBusy = true;
    try { diag = await api.diagnostics(); } catch (e) { diag = { error: e.message || String(e) }; }
    diagBusy = false;
    // No hybrid graphics found: the start-up check is not repeated for a week (runAtStart).
    if (diag && diag.findings && !diag.findings.some((x) => x.id === "hybridGpu")) store.set("gpuCleanAt", Date.now());
    if (page === "settings" && tab === "diagnostics") renderSettings();
    renderGpuBanner();
  }
  // Home screen warning for hybrid graphics (integrated + dedicated GPU working together), until the user hides it.
  function renderGpuBanner() {
    const banner = $("gpuBanner");
    const f = diag && diag.findings && diag.findings.find((x) => x.id === "hybridGpu");
    banner.hidden = !f || store.get("diagIgnored", []).includes("hybridGpu");
    if (banner.hidden) return;
    banner.innerHTML = "";
    const text = el("div", "");
    text.append(el("b", "", t(f.key, f.vars)), el("div", "desc", sentences(t(f.key + ".desc", f.vars))));
    const hide = el("button", "btn subtle", t("app.diag.ignore"));
    hide.type = "button";
    hide.addEventListener("click", () => {
      store.set("diagIgnored", store.get("diagIgnored", []).concat(["hybridGpu"]));
      renderGpuBanner();
    });
    banner.append(text, hide);
  }
  function renderDiagnostics(panel) {
    if (!diag) { runDiagnostics(); panel.append(group(t("app.diag.title"), [row(t("app.diag.running"), "", null)])); return; }
    if (diag.error) { panel.append(group(t("app.diag.title"), [row(t("app.toast.error", { msg: diag.error }), "", null)])); return; }
    const ignored = store.get("diagIgnored", []);
    const shown = diag.findings.filter((f) => f.level === "ok" || f.level === "error" || !ignored.includes(f.id));
    const rows = shown.map((f) => {
      let control = null;
      if (f.level === "warn" || f.level === "info") {
        control = el("button", "btn subtle", t("app.diag.ignore"));
        control.type = "button";
        control.addEventListener("click", () => { store.set("diagIgnored", ignored.concat([f.id])); renderSettings(); renderGpuBanner(); });
      }
      const r = row(t(f.key, f.vars), t(f.key + ".desc", f.vars) === f.key + ".desc" ? "" : t(f.key + ".desc", f.vars), control);
      r.classList.add("diag", "diag-" + f.level);
      r.querySelector(".title").prepend(el("span", "diag-dot " + f.level, ""));
      return r;
    });
    const again = el("button", "btn subtle", t("app.diag.again"));
    again.type = "button";
    again.addEventListener("click", () => { diag = null; renderSettings(); });
    const rep = el("button", "btn primary", t("app.diag.report"));
    rep.type = "button";
    rep.addEventListener("click", async () => {
      rep.disabled = true;
      try { const r = await api.diagnosticsReport(); toast(r && r.ok ? t("app.diag.reportDone") : t("app.toast.error", { msg: "report" })); }
      catch (e) { toast(t("app.toast.error", { msg: e.message || e })); }
      rep.disabled = false;
    });
    const tools = [row(t("app.diag.report.title"), t("app.diag.report.desc"), rep), row(t("app.diag.again.title"), "", again)];
    if (ignored.length) {
      const un = el("button", "btn subtle", t("app.diag.unignore"));
      un.type = "button";
      un.addEventListener("click", () => { store.set("diagIgnored", []); renderSettings(); renderGpuBanner(); });
      tools.push(row(t("app.diag.ignored", { n: ignored.length }), "", un));
    }
    panel.append(group(t("app.diag.title"), rows), group("", tools));
  }

  // ------------------------------------------------------------ performance
  // The performance analysis of this PC (src/service/performance.js): what it encodes in time at each size and
  // refresh rate, without a headset, and the resolution recommended from it (src/config/performance-verdict.js).
  const PERF = window.NewLinkPerformance;
  // The refresh rate of the shown headset: the chosen one when it offers it, else the default (engine.js streamRate).
  const DEFAULT_RATE = 90;
  const offeredRates = () => [...new Set(((viewedCaps() || {}).refreshRates || []).map(Math.round))].sort((a, b) => a - b);
  function chosenRate() {
    const hz = Math.round(Number(get("engine.refreshRate")) || 0), offered = offeredRates();
    return hz > 0 && (!offered.length || offered.includes(hz)) ? hz : DEFAULT_RATE;
  }
  const rateMeasured = () => perf.analysis.runs.some((r) => r.fps >= chosenRate());
  // What the performance tab judges by: the chosen rate, or the default when the analysis stops below it.
  const perfRate = () => (rateMeasured() ? chosenRate() : DEFAULT_RATE);
  let perf = null, perfProgress = null, perfError = null;
  let perfLoading = null;
  async function loadPerformance() {
    if (!perfLoading) {
      perfLoading = (async () => {
        try { perf = await api.performance(); } catch (e) { perf = { error: e.message || String(e) }; }
        perfLoading = null;
        if (page === "settings" && (tab === "performance" || tab === "streaming")) renderSettings();
      })();
    }
    await perfLoading;
    return perf;
  }
  // Streaming tab: how this PC handles a resolution, from the analysis (nothing before one exists).
  const perfLevelFor = (width) => (perf && perf.analysis ? PERF.verdict(perf.analysis, perfEncodeSize(width), perfRate()).level : "unknown");
  function perfOptionNote(width) {
    if (!perf) { loadPerformance(); return ""; }
    const level = perfLevelFor(width);
    return level === "tight" || level === "over" ? " · " + t("app.perf.opt." + level) : "";
  }
  // Under the resolution: a warning when the chosen one is too heavy or tight for this PC, or an offer to analyse it.
  function perfWarningRow() {
    if (!perf || perf.error) return null;
    const open = (label, run) => {
      const b = el("button", "btn subtle", label);
      b.type = "button";
      b.addEventListener("click", () => { tab = "performance"; store.set("tab", tab); renderSettings(); if (run) runPerformance(); });
      return b;
    };
    if (!perf.analysis) {
      if (!perf.available) return null;
      return row(t("app.perf.warn.none"), t("app.perf.warn.none.desc"), open(t("app.perf.start"), true));
    }
    if (!rateMeasured()) return perf.available ? row(t("app.perf.warn.rate", { fps: chosenRate() }), t("app.perf.warn.rate.desc"), open(t("app.perf.again"), true)) : null;
    const res = get("game.resolution") || "hd";
    const width = (RES.find(([id]) => id === res) || RES[2])[1];
    const v = PERF.verdict(perf.analysis, perfEncodeSize(width), perfRate());
    if (v.level !== "tight" && v.level !== "over") return null;
    const r = row(t("app.perf.warn." + v.level), t("app.perf.level." + v.level, {
      ms: v.busyMs != null ? perfNum(v.busyMs) : "?", budget: perfNum(1000 / perfRate()) }), open(t("app.perf.warn.see"), false));
    r.classList.add("diag", "diag-" + (v.level === "over" ? "error" : "warn"));
    r.querySelector(".title").prepend(perfDot(v.level));
    return r;
  }
  async function runPerformance() {
    if (perfProgress) return;
    perfProgress = { done: 0, total: 1, step: "" };
    perfError = null;
    store.set("perfIntroDone", true);
    if (page === "settings" && tab === "performance") renderSettings();
    let r;
    try { r = await api.performanceRun(); } catch (e) { r = { ok: false, reason: "failed", message: e.message || String(e) }; }
    perfProgress = null;
    if (r && r.ok) {
      perf = Object.assign({}, perf, { analysis: r.analysis });
      toast(t("app.perf.done"));
    } else {
      const reason = r && r.reason;
      perfError = ["steamvr", "desktop", "running"].includes(reason) ? t("app.perf.err." + reason)
        : t("app.perf.err.failed", { msg: (r && (r.message || r.reason)) || "?" });
    }
    if (page === "settings" && tab === "performance") renderSettings();
  }
  api.on("performance-progress", (p) => {
    perfProgress = p;
    const bar = document.querySelector(".perf-progress > span"), step = $("perfStep");
    if (bar && step) { bar.style.width = Math.round(100 * p.done / Math.max(1, p.total)) + "%"; step.textContent = perfStepLabel(p.step); }
    else if (page === "settings" && tab === "performance") renderSettings();
  });
  function perfStepLabel(step) {
    const m = /^encode (\d+) px (\d+) Hz$/.exec(step || "");
    if (m) return t("app.perf.step.encode", { size: m[1], fps: m[2] });
    const q = /^quality (\d+) px$/.exec(step || "");
    if (q) return t("app.perf.step.quality", { size: q[1] });
    return t("app.perf.step.start");
  }
  // The size sent per eye for a render width, with the edge compression or the foveated encoder as set now (as the
  // square of as many pixels, which is what the analysis measures).
  function perfEncodeSize(width) {
    if (get("game.foveated")) { const s = gazeSize(width); return Math.round(Math.sqrt(s.width * s.height)); }
    if (!get("game.edgeCompression")) return width;
    return sentSize(width, zoneValues());
  }
  const perfPresets = () => Object.fromEntries(RES.map(([id, w]) => [id, { width: w }]));
  const perfNum = (v) => Number(v).toLocaleString(document.documentElement.lang || "en", { minimumFractionDigits: 1, maximumFractionDigits: 1 });
  function perfDot(level) { return el("span", "diag-dot " + ({ ok: "ok", tight: "warn", over: "error" }[level] || ""), ""); }
  function renderPerformance(panel) {
    if (!perf) { loadPerformance(); panel.append(group(t("app.perf.title"), [row(t("app.perf.loading"), "", null)])); return; }
    if (perf.error) { panel.append(group(t("app.perf.title"), [row(t("app.toast.error", { msg: perf.error }), "", null)])); return; }
    const a = perf.analysis;
    const lang = document.documentElement.lang || "en";
    // The analysis itself: start it again, or follow it.
    const head = [];
    if (perfProgress) {
      const r = row(t("app.perf.running"), t("app.perf.running.desc"), null, { stack: true });
      const bar = el("div", "perf-progress"), fill = el("span", "");
      fill.style.width = Math.round(100 * perfProgress.done / Math.max(1, perfProgress.total)) + "%";
      bar.appendChild(fill);
      const step = el("div", "desc", perfStepLabel(perfProgress.step));
      step.id = "perfStep";
      r.append(bar, step);
      head.push(r);
    } else {
      const go = el("button", "btn " + (a ? "subtle" : "primary"), t(a ? "app.perf.again" : "app.perf.start"));
      go.type = "button";
      go.disabled = !perf.available;
      go.addEventListener("click", () => runPerformance());
      const desc = !perf.available ? t("app.perf.missing")
        : a ? t("app.perf.last", { date: new Date(a.date).toLocaleString(lang), seconds: Math.round(a.seconds || 0) })
        : t("app.perf.none");
      head.push(row(t(a ? "app.perf.again.title" : "app.perf.start.title"), desc, go));
    }
    if (perfError) { const r = row(perfError, "", null); r.classList.add("diag", "diag-error"); head.push(r); }
    const gpuNames = diag && diag.facts && (diag.facts.gpus || []).map((g) => g.name);
    if (a && PERF.outdated(a, gpuNames)) { const r = row(t("app.perf.outdated"), t("app.perf.outdated.desc"), null); r.classList.add("diag", "diag-warn"); head.push(r); }
    panel.append(group(t("app.perf.title"), head));
    if (!a) return;

    // This PC: the GPU tested and its encoders.
    const sys = a.system || {}, gpu = (sys.gpus || []).find((g) => g.tested) || {}, enc = a.encoders || {};
    const codecs = ["hevc", "h264", "av1"].filter((c) => enc[c]).map((c) => ({ hevc: "HEVC", h264: "H.264", av1: "AV1" })[c]);
    panel.append(group(t("app.perf.pc"), [
      row(gpu.name || "?", t("app.perf.gpu.desc", { vram: Math.round((gpu.vramMB || 0) / 1024), driver: gpu.driver || "?" }), null),
      row(t("app.perf.encoders"), codecs.length ? codecs.join(" · ") : t("app.perf.encoders.none"), null),
      row(t("app.perf.tenBit"), t(enc.hevc10bitP010 === "ok" ? "app.perf.tenBit.yes" : "app.perf.tenBit.no"), null),
      sys.cpu ? row(t("app.perf.cpu"), String(sys.cpu).trim() + " · " + t("app.perf.memory", { gb: Math.round(sys.memoryGB || 0) }), null) : null,
    ]));

    // The recommendation, and how the current resolution fares.
    const rec = PERF.recommend(a, { fps: perfRate(), presets: perfPresets(), encodeSize: perfEncodeSize });
    const curRes = get("game.resolution") || "hd";
    const curWidth = (RES.find(([id]) => id === curRes) || RES[2])[1];
    const cur = PERF.verdict(a, perfEncodeSize(curWidth), perfRate());
    const recRows = [];
    if (rec) {
      const use = el("button", "btn primary", t("app.perf.apply"));
      use.type = "button";
      use.disabled = rec.resolution === curRes || rec.verdict.level !== "ok";
      use.addEventListener("click", () => apply({ "game.resolution": rec.resolution }));
      const r = row(t("app.perf.rec", { name: t("app.res." + rec.resolution), width: rec.width }),
        rec.verdict.level === "ok" ? t("app.perf.rec.desc", { sent: rec.encodeSize, fps: perfRate() }) : t("app.perf.rec.none"), use);
      r.querySelector(".title").prepend(perfDot(rec.verdict.level));
      recRows.push(r);
    }
    const cr = row(t("app.perf.current", { name: t("app.res." + curRes) }), t("app.perf.level." + cur.level, {
      ms: cur.busyMs != null ? perfNum(cur.busyMs) : "?", budget: perfNum(1000 / perfRate()) }), null);
    cr.querySelector(".title").prepend(perfDot(cur.level));
    recRows.push(cr);
    panel.append(group(t("app.perf.recTitle", { fps: perfRate() }), recRows));

    // Every size and rate measured: the slowest 1 % of frames against the frame time, and the picture quality.
    const rates = [...new Set(a.runs.map((r) => r.fps))].sort((x, y) => x - y);
    const sizes = [...new Set(a.runs.map((r) => r.size))].sort((x, y) => x - y);
    const table = el("table", "perf-table");
    const hr = el("tr", "");
    hr.append(el("th", "", t("app.perf.table.size")), ...rates.map((f) => el("th", "", f + " Hz")), el("th", "", t("app.perf.table.quality")));
    table.appendChild(hr);
    for (const s of sizes) {
      const tr = el("tr", "");
      tr.appendChild(el("td", "", s + " px"));
      for (const f of rates) {
        const run = a.runs.find((r) => r.size === s && r.fps === f) || {};
        const v = run.error ? { level: "over" } : PERF.verdict(a, s, f);
        const td = el("td", "");
        td.append(perfDot(v.level), document.createTextNode(run.busyP99Ms != null ? perfNum(run.busyP99Ms) + " ms" : "—"));
        td.title = run.error ? t("app.perf.table.skipped")
          : t("app.perf.level." + v.level, { ms: run.busyP99Ms != null ? perfNum(run.busyP99Ms) : "?", budget: perfNum(1000 / f) });
        tr.appendChild(td);
      }
      const q = (a.quality || []).find((x) => x.size === s);
      const qtd = el("td", "", q && q.psnr != null ? perfNum(q.psnr) + " dB" : "—");
      if (q && q.psnrDark != null) qtd.title = t("app.perf.table.dark", { db: perfNum(q.psnrDark) });
      tr.appendChild(qtd);
      table.appendChild(tr);
    }
    const wrap = el("div", "row stack");
    wrap.append(table, el("div", "desc", t("app.perf.table.desc", { bitrate: a.bitrateMbps || 150 })));
    panel.append(group(t("app.perf.table.title"), [wrap]));
  }
  // First start: offer the analysis once (a later one stays in the Performance tab).
  async function offerPerformance() {
    if (store.get("perfIntroDone", false)) return;
    const p = await loadPerformance();
    if (!p || p.error || p.analysis || !p.available || p.running) return;
    $("perfDialog").hidden = false;
    $("perfStart").focus();
  }
  $("perfLater").addEventListener("click", () => { store.set("perfIntroDone", true); $("perfDialog").hidden = true; });
  $("perfDialog").addEventListener("keydown", (e) => { if (e.key === "Escape") $("perfLater").click(); });
  $("perfStart").addEventListener("click", () => {
    $("perfDialog").hidden = true;
    tab = "performance"; store.set("tab", tab);
    showPage("settings");
    runPerformance();
  });

  // ------------------------------------------------------------ getting-started guide
  // A tour of the window (index.html #guide), opened by itself once after a fresh install (src/config/guide.js) and
  // again from the header's help button or Settings, General. Each step shows a page and points at one element; the
  // last one leads to the performance analysis of this PC. Presets are described in general terms on purpose: their
  // names and number change with presets.json.
  const GUIDE = window.NewLinkGuide;
  const GUIDE_STEPS = [
    { id: "welcome" },
    { id: "theme" },     // choices in the card: the window's theme
    { id: "startup" },   // and whether NewLink starts with Windows
    { id: "audio" },     // the PC sound sent to the headset and where its microphone goes: automatic (the default)
                         // or devices picked by hand
    { id: "nav", target: "#nav" },
    { id: "headset", page: "home", target: ".hero" },
    { id: "tiles", page: "home", target: "#tiles" },
    { id: "presets", page: "home", target: "#presets" },
    { id: "pairing", page: "settings", tab: "streaming", target: "#profileBar" },
    { id: "streaming", page: "settings", tab: "streaming", target: '#settingsTabs [data-tab="streaming"]' },
    { id: "tabs", page: "settings", tab: "streaming", target: "#settingsTabs" },
    { id: "logger", page: "logger", target: '#nav .tab[data-page="logger"]' },
    { id: "help", target: "#guideBtn" },
    { id: "perf", page: "settings", tab: "performance", target: '.panel[data-tab="performance"] .group' },
  ];
  let guideStep = -1, guideTimer = null, guideFrom = null;
  function openGuide() {
    if (guideStep >= 0) return;
    for (const id of ["perfDialog", "askDialog"]) $(id).hidden = true;
    guideFrom = { page, tab };
    // The page behind can be seen, not used (the dialogs above the guide, such as pairing, stay usable).
    document.querySelector(".stage").inert = true;
    $("guide").hidden = false;
    guideStep = 0;
    showGuideStep();
    // Pages re-render with live data and the window can be resized: keep the hole on its element.
    guideTimer = setInterval(placeGuide, 300);
  }
  function closeGuide(completed) {
    if (guideStep < 0) return;
    guideStep = -1;
    guideRefill = null;
    clearInterval(guideTimer);
    $("guide").hidden = true;
    document.querySelector(".stage").inert = false;
    const change = GUIDE.closed(completed);
    for (const [k, v] of Object.entries(change)) setLocal(k, v);
    Promise.resolve(api.setSettings(change)).catch((e) => toast(t("app.toast.error", { msg: e.message || e })));
    if (!completed && guideFrom) {   // skipped: back where the user was
      tab = guideFrom.tab; store.set("tab", tab);
      showPage(guideFrom.page);
    }
    $("guideBtn").focus();
  }
  // The last step: what the analysis can do on this PC (it needs newlink_analyzer.exe and no analysis running).
  function guidePerfState() {
    if (!perf || perf.error || !perf.available) return "missing";
    if (perfProgress || perf.running) return "running";
    return perf.analysis ? "done" : "ready";
  }
  async function showGuideStep() {
    const step = GUIDE_STEPS[guideStep];
    if (step.page === "settings" && step.tab) { tab = step.tab; store.set("tab", tab); }
    if (step.page && step.page !== page) showPage(step.page);
    else if (step.page === "settings") renderSettings();
    if (step.id === "presets") $("presetFold").open = true;   // for the tour only: the user's choice is kept
    if (step.id === "perf") { await loadPerformance(); if (GUIDE_STEPS[guideStep] !== step) return; }
    const last = guideStep === GUIDE_STEPS.length - 1;
    $("guideCount").textContent = t("app.guide.count", { n: guideStep, total: GUIDE_STEPS.length - 1 });
    $("guideCount").hidden = guideStep === 0;
    $("guideTitle").textContent = t("app.guide." + step.id + ".title");
    let body = t("app.guide." + step.id + ".body");
    if (step.id === "perf") {
      const s = guidePerfState();
      if (s !== "ready") body += "\n\n" + (s === "missing" ? t("app.perf.missing") : t("app.guide.perf." + s));
      // The analysis does not run beside SteamVR (same encoder): say so before the user starts it.
      else if (state.headset && state.headset.steamvr === "running") body += "\n\n" + t("app.perf.err.steamvr");
    }
    $("guideBody").textContent = body;
    const extra = $("guideExtra");
    extra.replaceChildren();
    if (step.id === "theme") { const fill = () => extra.replaceChildren(themeChoices(fill)); fill(); }
    if (step.id === "startup") extra.appendChild(row(t("app.general.startup"), "", startupSwitch()));
    // The Audio tab's sound source and microphone rows, redrawn by renderAll after a change (a choice between
    // automatic and by hand swaps the rows).
    guideRefill = step.id !== "audio" ? null : () => {
      extra.replaceChildren(group(t("app.audio.headset.title"), sourceRows()), group(t("app.audio.mic.title"), micRows()));
    };
    if (guideRefill) guideRefill();
    $("guideCard").classList.toggle("wide", step.id === "audio");
    extra.hidden = !extra.childElementCount;
    $("guideSkip").textContent = t(last ? "app.guide.perf.later" : "app.guide.skip");
    $("guideBack").textContent = t("app.guide.back");
    $("guideBack").hidden = guideStep === 0;
    $("guideNext").textContent = t(guideStep === 0 ? "app.guide.start" : !last ? "app.guide.next"
      : guidePerfState() === "ready" ? "app.guide.perf.start" : "app.guide.finish");
    $("guideSkip").hidden = last && guidePerfState() !== "ready";
    const target = step.target && document.querySelector(step.target);
    if (target) target.scrollIntoView({ block: "nearest", behavior: "smooth" });
    placeGuide();
    $("guideNext").focus();
  }
  // Puts the hole over the step's element and the card next to it (below, above, then beside), inside the window.
  function placeGuide() {
    if (guideStep < 0) return;
    const step = GUIDE_STEPS[guideStep], spot = $("guideSpot"), card = $("guideCard");
    const target = step.target && document.querySelector(step.target);
    const r = target && target.getBoundingClientRect();
    const W = window.innerWidth, H = window.innerHeight, cw = card.offsetWidth, ch = card.offsetHeight, gap = 14, pad = 8;
    if (!r || r.width < 2 || r.height < 2) {   // nothing to point at (an empty profile bar): the card alone, centred
      spot.classList.add("none");
      card.style.left = Math.round((W - cw) / 2) + "px";
      card.style.top = Math.round((H - ch) / 2) + "px";
      return;
    }
    spot.classList.remove("none");
    const top = Math.max(pad, r.top - 6), bottom = Math.min(H - pad, r.bottom + 6);
    Object.assign(spot.style, { left: (r.left - 6) + "px", top: top + "px", width: (r.width + 12) + "px", height: Math.max(0, bottom - top) + "px" });
    const clampX = (x) => Math.min(Math.max(16, x), W - cw - 16), clampY = (y) => Math.min(Math.max(16, y), H - ch - 16);
    let x, y;
    if (bottom + gap + ch <= H - 16) { x = clampX(r.left); y = bottom + gap; }
    else if (top - gap - ch >= 16) { x = clampX(r.left); y = top - gap - ch; }
    else if (r.right + 6 + gap + cw <= W - 16) { x = r.right + 6 + gap; y = clampY(r.top); }
    else if (r.left - 6 - gap - cw >= 16) { x = r.left - 6 - gap - cw; y = clampY(r.top); }
    else { x = clampX((W - cw) / 2); y = H - ch - 16; }   // a large element: the card over its bottom
    card.style.left = Math.round(x) + "px";
    card.style.top = Math.round(y) + "px";
  }
  $("guideNext").addEventListener("click", () => {
    if (guideStep < 0) return;
    if (guideStep < GUIDE_STEPS.length - 1) { guideStep++; showGuideStep(); return; }
    // Last step: start the analysis when it can run; its progress shows in the Performance tab behind.
    const run = guidePerfState() === "ready";
    store.set("perfIntroDone", true);
    closeGuide(true);
    if (run) runPerformance();
  });
  $("guideBack").addEventListener("click", () => { if (guideStep > 0) { guideStep--; showGuideStep(); } });
  $("guideSkip").addEventListener("click", () => {
    if (guideStep === GUIDE_STEPS.length - 1) { store.set("perfIntroDone", true); closeGuide(true); }   // "Later"
    else closeGuide(false);
  });
  $("guide").addEventListener("keydown", (e) => {
    if (e.key === "Escape") { e.stopPropagation(); $("guideSkip").click(); }
    else if (e.key === "ArrowRight") $("guideNext").click();
    else if (e.key === "ArrowLeft") $("guideBack").click();
  });
  $("guideBtn").addEventListener("click", openGuide);
  window.addEventListener("resize", placeGuide);

  // ------------------------------------------------------------ home
  const TILES = [
    { key: "fps", unit: "fps", fmt: (v) => v.toFixed(0) },
    { key: "latencyMs", unit: "ms", fmt: (v) => v.toFixed(0) },
    { key: "bitrateMbps", unit: "Mb/s", fmt: (v) => v.toFixed(0) },
    { key: "gpu", unit: "%", fmt: (v) => v.toFixed(0) },
  ];

  function renderTiles() {
    const box = $("tiles");
    if (!box.children.length) {
      for (const d of TILES) {
        const tile = el("div", "tile hoverable");
        tile.dataset.key = d.key;
        tile.append(el("div", "label"), el("div", "value"), el("canvas"));
        box.appendChild(tile);
      }
    }
    for (const d of TILES) {
      const tile = box.querySelector(`[data-key="${d.key}"]`);
      tile.querySelector(".label").textContent = t("app.stat." + d.key);
      const v = state.stats[d.key];
      const val = tile.querySelector(".value");
      // Frame rate only means something while a game streams; the others as soon as the headset is connected.
      const shown = d.key === "fps" ? state.headset.streaming : state.headset.live;
      val.textContent = shown && Number.isFinite(v) ? d.fmt(v) : "—";
      val.appendChild(el("small", "", d.unit));
      spark(tile.querySelector("canvas"), history[d.key]);
    }
  }

  function spark(canvas, data) {
    const dpr = window.devicePixelRatio || 1, w = canvas.clientWidth, h = canvas.clientHeight;
    if (!w) return;
    canvas.width = w * dpr; canvas.height = h * dpr;
    const c = canvas.getContext("2d");
    c.setTransform(dpr, 0, 0, dpr, 0, 0);
    if (data.length < 2) return;
    const lo = Math.min(...data), hi = Math.max(...data), span = hi - lo || 1;
    const x = (i) => i / (data.length - 1) * w, y = (v) => h - 4 - (v - lo) / span * (h - 10);
    const accent = getComputedStyle(document.documentElement).getPropertyValue("--accent").trim();
    const grad = c.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, accent + "55"); grad.addColorStop(1, accent + "00");
    c.beginPath(); data.forEach((v, i) => (i ? c.lineTo(x(i), y(v)) : c.moveTo(x(i), y(v))));
    c.lineTo(w, h); c.lineTo(0, h); c.closePath(); c.fillStyle = grad; c.fill();
    c.beginPath(); data.forEach((v, i) => (i ? c.lineTo(x(i), y(v)) : c.moveTo(x(i), y(v))));
    c.strokeStyle = accent; c.lineWidth = 1.6; c.stroke();
  }

  // The streaming presets of the shown headset's model (src/presets/sets.js): its own set, or the default presets.
  const currentPresets = () => window.NewLinkPresetSets.presetsFor(presetData, model().id, state.gpus);

  function renderPresets() {
    const box = $("presets");
    box.innerHTML = "";
    const presets = currentPresets();
    const current = window.NewLinkPresetSets.matchPreset(presets, get);
    // Folded, the title says which one is in use.
    const active = presets.find((p) => p.id === current);
    $("presetState").textContent = !active ? t("app.home.custom") : $("presetFold").open ? "" : t("preset." + active.base + ".name");
    for (const p of presets) {
      const b = el("button", "preset hoverable" + (p.id === current ? " on" : ""));
      b.type = "button";
      const s = p.settings;
      b.append(el("div", "name", t(p.name)), el("div", "desc", sentences(t(p.key + ".description"))));
      const chips = el("div", "chips");
      const res = s["game.resolution"];
      chips.append(el("span", "chip", t("app.res." + res) + " · " + s["game.bitrate." + res] + " Mb/s"),
        el("span", "chip", Number(s["game.sharpenRate"]) > 0 ? t("app.home.sharpen", { n: s["game.sharpenRate"] }) : t("app.home.sharpenOff")));
      if (p.id === current) chips.appendChild(el("span", "chip check", "✓ " + t("app.home.active")));
      b.appendChild(chips);
      b.addEventListener("click", () => apply(Object.assign({}, s)));
      box.appendChild(b);
    }
  }

  // Headset drawing, front view. The silhouette follows the model's `art` (src/device/models.js), the plate its `front`
  // colour (champagne gold on PICO 4 Pro and PICO 4 Enterprise). Simplified original drawings, no brand logos.
  const FRONTS = {
    // Brushed champagne: a light band across the middle, darker towards two corners.
    gold: [["0", "#b9a67a"], [".42", "#e9dfc6"], [".5", "#f4eedf"], [".58", "#e3d7b9"], ["1", "#a8946a"]],
    dark: [["0", "#3a3f4b"], ["1", "#11141a"]],
    white: [["0", "#f6f7f9"], ["1", "#cfd4dc"]],
    black: [["0", "#24272d"], ["1", "#050607"]],
    charcoal: [["0", "#565964"], ["1", "#2c2e35"]],
    // Dark tinted glass (Vision Pro), a little lighter at the bottom.
    glass: [["0", "#262d3b"], [".5", "#0b0e15"], ["1", "#1d2330"]],
    // Black glossy visor, its lower third greyer (reflection of the ground).
    visor: [["0", "#191b1f"], [".55", "#0b0c0f"], [".6", "#25282d"], ["1", "#2d3036"]],
    mirror: [["0", "#b4b8bf"], [".46", "#6d727a"], [".5", "#17191d"], ["1", "#08090b"]],
  };
  const SHELLS = { light: ["#ffffff", "#d9dde5"], dark: ["#4a4f5a", "#23262d"], grey: ["#8a8f99", "#4b4f57"], black: ["#33363d", "#17191d"],
    silver: ["#e4e7eb", "#9ea3ab"] };
  const svgCams = (pts, color, r = 3) => pts.map(([x, y]) => `<circle cx="${x}" cy="${y}" r="${r}" fill="${color}"/>`).join("");
  // Rounded rectangle as path data, so that one path can hold several separate shapes (the XR Elite's two lenses).
  const svgRoundRect = (x, y, w, h, r) => `M${x + r} ${y}H${x + w - r}Q${x + w} ${y} ${x + w} ${y + r}V${y + h - r}`
    + `Q${x + w} ${y + h} ${x + w - r} ${y + h}H${x + r}Q${x} ${y + h} ${x} ${y + h - r}V${y + r}Q${x} ${y} ${x + r} ${y}Z`;
  const svgPill =(cx, cy, w, h, color) => `<rect x="${cx - w / 2}" y="${cy - h / 2}" width="${w}" height="${h}" rx="${Math.min(w, h) / 2}" fill="${color}"/>`;
  // Quest 3 and 3S body: wide at the top, narrowing towards the bottom.
  const QUEST_BODY = "M28 13H132Q153 13 153 34V46Q153 70 128 74Q114 76 100 76H60Q46 76 32 74Q7 70 7 46V34Q7 13 28 13Z";
  const QUEST_FACE = "M30 17H130Q149 17 149 35V46Q149 67 126 70Q113 72 100 72H60Q47 72 34 70Q11 67 11 46V35Q11 17 30 17Z";
  // PICO 4 family body: white frame with a nose cutout, and the plate inset in it.
  const PICO4_BODY = "M30 12H130Q154 12 154 38V50Q154 76 130 78H104Q96 78 91 72Q86 67 80 67Q74 67 69 72Q64 78 56 78H30Q6 76 6 50V38Q6 12 30 12Z";
  const PICO4_FACE = "M32 20H128Q146 20 146 38V48Q146 64 128 65H102Q95 65 90 61Q86 58 80 58Q74 58 70 61Q65 65 58 65H32Q14 64 14 48V38Q14 20 32 20Z";
  const picoGrille = (y) => svgPill(80, y, 20, 3.4, "#9aa0aa") + Array.from({ length: 9 }, (_, i) => svgPill(72.5 + i * 1.9, y, .7, 1.8, "#4a505b")).join("");
  // Each silhouette: shell (outer body) and plate (front face) boxes as [x, y, w, h, rx], then the details on the plate.
  const ARTS = {
    // PICO 4, 4 Pro, 4 Enterprise: white frame with a nose cutout around the plate (glossy black, or brushed champagne
    // on the Pro and Enterprise) with a small hole in its middle, vent grilles above and below the plate, a camera at
    // each frame corner.
    pico4: (front) => ({
      shell: PICO4_BODY, plate: PICO4_FACE, sheenBox: [14, 20, 132], sheen: front === "gold" ? "0" : ".08",
      details: `<path d="${PICO4_FACE}" fill="none" stroke="#b9bec7" stroke-width=".8"/>`
        + svgCams([[80, 39]], front === "gold" ? "#3a2f1f" : "#2b2e35", 1.5) + picoGrille(16) + picoGrille(62.5)
        + svgCams([[17, 22], [143, 22], [24, 67], [136, 67]], "#2b2f37", 2.2),
    }),
    // PICO 4 Ultra (black plate) and Ultra Enterprise (white plate): the PICO 4 body, a black bar with a stereo camera at
    // each end across the plate, grilles above and below the plate, a camera at each frame corner.
    pico4ultra: () => ({
      shell: PICO4_BODY, plate: PICO4_FACE, sheenBox: [14, 20, 132],
      details: `<path d="${PICO4_FACE}" fill="none" stroke="#b9bec7" stroke-width=".8"/>`
        + svgPill(80, 42, 62, 12, "#15171c") + `<rect x="79.6" y="37" width=".8" height="10" fill="#2c3037"/>`
        + [56, 104].map((x) => `<circle cx="${x}" cy="42" r="4" fill="#2b2e35"/><circle cx="${x}" cy="42" r="2.4" fill="#3d4f66"/><circle cx="${x - .8}" cy="41.2" r=".8" fill="#9fb3cc"/>`).join("")
        + picoGrille(16) + picoGrille(62.5) + svgCams([[17, 22], [143, 22], [24, 67], [136, 67]], "#2b2f37", 2.2),
    }),
    // PICO Neo3 (and Pro Eye, same outside): white body, dark grey band on its lower third, a vent grille on the top
    // edge, small cameras at the top corners and larger ones in the grey band.
    neo3: () => ({
      back: `<rect x="32" y="64" width="96" height="20" rx="9" fill="#2a2d34"/>`,
      shell: [8, 13, 144, 66, 22], plate: [10, 15, 140, 62, 20],
      details: `<path d="M10 53Q80 46 150 53V57Q150 77 130 77H30Q10 77 10 57Z" fill="#62666e"/>`
        + svgPill(80, 19, 26, 4, "#2a2d33") + Array.from({ length: 10 }, (_, i) => svgPill(69.5 + i * 2.33, 19, .8, 2.2, "#8a8f99")).join("")
        + svgCams([[22, 25], [138, 25]], "#2b2f37", 1.8)
        + [[22, 65], [138, 65]].map(([x, y]) => `<circle cx="${x}" cy="${y}" r="3.2" fill="#1c1f24"/><circle cx="${x}" cy="${y}" r="1.3" fill="#4a505b"/>`).join(""),
    }),
    // Quest 2: softly rounded matte white front, two cameras low on its sides and two small ones on the upper corners,
    // grey strap mounts on the sides, the fabric strap on top with the dark face cushion behind it.
    quest2: () => ({
      back: `<rect x="40" y="5" width="80" height="10" rx="4" fill="#2a2d34"/><rect x="72" y="0" width="16" height="14" rx="2" fill="#d9dce1"/>`
        + `<rect x="5" y="31" width="12" height="24" rx="4" fill="#c4c8ce"/><rect x="143" y="31" width="12" height="24" rx="4" fill="#c4c8ce"/>`,
      shell: [14, 8, 132, 76, 30], plate: [16, 10, 128, 72, 28], sheen: ".25",
      details: svgCams([[22, 20], [138, 20]], "#2b2f37", 1.6)
        + [[42, 72], [118, 72]].map(([x, y]) => `<circle cx="${x}" cy="${y}" r="3" fill="#2b2f37"/><circle cx="${x}" cy="${y}" r="1.5" fill="#4a505b"/><circle cx="${x}" cy="${y}" r=".6" fill="#101216"/>`).join(""),
    }),
    // Quest 3: one-piece white body, narrower at the bottom, with three identical sensor pills grouped in the middle.
    quest3: () => ({
      back: `<rect x="30" y="62" width="100" height="20" rx="9" fill="#2a2d34"/>`,
      shell: QUEST_BODY, plate: QUEST_FACE, sheenBox: [12, 18, 136],
      details: [62, 80, 98].map((x) => svgPill(x, 47, 11, 25, "#1c1f25") + svgPill(x - 1.5, 41, 2.2, 7, "#3a3f49")).join(""),
    }),
    // Quest 3S: same body, a triangle of three cameras on each side of the middle, straight on the white.
    quest3s: () => ({
      back: `<rect x="30" y="62" width="100" height="20" rx="9" fill="#2a2d34"/>`,
      shell: QUEST_BODY, plate: QUEST_FACE, sheenBox: [12, 18, 136],
      details: [[56, -1], [104, 1]].map(([x, s]) => svgCams([[x - 4 * s, 43], [x - 4 * s, 55]], "#16181d", 3.4)
        + svgCams([[x + 5 * s, 49]], "#16181d", 4)).join(""),
    }),
    // Quest Pro: tall glossy black visor with round sides and a wide nose arch, the head dome behind it; two large
    // discs in its lower half, each with a camera on its outer side, and a third camera in the middle.
    questpro: () => ({
      back: `<defs><linearGradient id="hmdDome" x1="0" x2="0" y1="0" y2="1"><stop offset="0" stop-color="#3a3e46"/><stop offset="1" stop-color="#1c1f24"/></linearGradient></defs>`
        + `<path d="M32 34Q34 2 80 2Q126 2 128 34Z" fill="url(#hmdDome)"/>`,
      shell: "M44 27H116Q141 27 142 54Q142 85 116 87H101Q91 87 87 81Q84 76 80 76Q76 76 73 81Q69 87 59 87H44Q18 85 18 54Q19 27 44 27Z",
      plate: "M44 30H116Q138 30 139 54Q139 82 116 84H100Q92 84 88 78Q84 73 80 73Q76 73 72 78Q68 84 60 84H44Q21 82 21 54Q22 30 44 30Z",
      shellColor: "dark", frontDir: "vertical", sheen: "0",
      details: [28, 128].map((x) => `<rect x="${x}" y="34" width="5" height="24" rx="2.5" fill="#fff" opacity=".09"/>`).join("")
        + [[60, 54], [100, 106]].map(([x, cam]) => `<circle cx="${x}" cy="67" r="9.5" fill="#3b3f47"/>`
          + `<circle cx="${cam}" cy="69" r="2.3" fill="#656c78"/><circle cx="${cam}" cy="69" r="1" fill="#15171b"/>`).join("")
        + `<circle cx="80" cy="62" r="4.6" fill="#3b3f47"/><circle cx="80" cy="62" r="2.2" fill="#656c78"/><circle cx="80" cy="62" r="1" fill="#15171b"/>`,
    }),
    // Oculus Quest (first model): charcoal rounded front, two cameras on the upper corners and two on the bottom edge,
    // strap mounts on the sides and on top.
    quest1: () => ({
      back: `<rect x="72" y="0" width="16" height="14" rx="2" fill="#2e3036"/>`
        + `<rect x="3" y="30" width="11" height="22" rx="3" fill="#2e3036"/><rect x="146" y="30" width="11" height="22" rx="3" fill="#2e3036"/>`,
      shell: [11, 10, 138, 72, 28], plate: [13, 12, 134, 68, 26], shellColor: "black", sheen: ".06",
      details: [[30, 22], [130, 22], [56, 79], [104, 79]].map(([x, y]) => `<circle cx="${x}" cy="${y}" r="3" fill="#24262c"/><circle cx="${x}" cy="${y}" r="1.6" fill="#5a6a88"/><circle cx="${x}" cy="${y}" r=".7" fill="#101216"/>`).join(""),
    }),
    // Samsung Galaxy XR: glossy black visor with a nose arch in a thin silver rim, the grey head dome behind it, grey side
    // bands, faint cameras behind the visor glass.
    galaxyxr: () => ({
      back: `<defs><linearGradient id="hmdDome" x1="0" x2="0" y1="0" y2="1"><stop offset="0" stop-color="#a9adb3"/><stop offset="1" stop-color="#6d7178"/></linearGradient></defs>`
        + `<path d="M28 34Q30 3 80 3Q130 3 132 34Z" fill="url(#hmdDome)"/>`
        + `<rect x="1" y="40" width="12" height="14" rx="3" fill="#8a8e95"/><rect x="147" y="40" width="12" height="14" rx="3" fill="#8a8e95"/>`,
      shell: "M40 23H120Q149 23 150 52Q150 83 124 85H103Q93 85 88 79Q84 74 80 74Q76 74 72 79Q67 85 57 85H36Q10 83 10 52Q11 23 40 23Z",
      plate: "M40 26H120Q146 26 147 52Q147 80 124 82H102Q94 82 89 76Q85 71 80 71Q75 71 71 76Q66 82 58 82H36Q13 80 13 52Q14 26 40 26Z",
      sheenBox: [13, 26, 134], shellColor: "silver", sheen: ".1",
      details: svgCams([[44, 36], [116, 36], [58, 56], [102, 56], [36, 72], [124, 72]], "#2a2d33", 1.6),
    }),
    // Apple Vision Pro: curved dark glass with almost round sides and a smooth nose arch in a thin silver frame, a light
    // reflection band along the top. Low on each side, a dark patch holds a high-resolution camera and a front IR camera
    // (the outer one lower); faint above the arch, the TrueDepth camera, the LiDAR and the IR projector; IR cameras on
    // the sides.
    visionpro: () => {
      const plate = "M36 9Q80 6 124 9Q150 11 150 42Q150 78 128 82Q112 84 101 79Q92 74 88 70Q84 66.5 80 66.5Q76 66.5 72 70"
        + "Q68 74 59 79Q48 84 32 82Q10 78 10 42Q10 11 36 9Z";
      const cam = ([x, y]) => `<circle cx="${x}" cy="${y}" r="3.4" fill="#1c2028"/><circle cx="${x}" cy="${y}" r="1.8" fill="#3d4452"/><circle cx="${x - .6}" cy="${y - .6}" r=".6" fill="#8d9ab0"/>`;
      const faint = ([x, y, r]) => `<circle cx="${x}" cy="${y}" r="${r}" fill="none" stroke="#2c3240" stroke-width=".6" opacity=".55"/>`;
      return {
        back: `<rect x="0" y="34" width="10" height="18" rx="4" fill="#8d9096"/><rect x="150" y="34" width="10" height="18" rx="4" fill="#8d9096"/>`,
        shell: "M36 6Q80 3 124 6Q153 8 153 42Q153 81 128 85Q111 87 100 82Q91 77 87 73Q84 69.5 80 69.5Q76 69.5 73 73"
          + "Q69 77 60 82Q49 87 32 85Q7 81 7 42Q7 8 36 6Z",
        plate, shellColor: "silver", frontDir: "vertical", sheen: "0",
        details: `<path d="${plate}" fill="none" stroke="#6a7a9a" stroke-width=".9" opacity=".7"/>`
          + `<path d="M34 14Q80 11 126 14Q127 20 122 20Q80 17.5 38 20Q33 20 34 14Z" fill="#a9b6cf" opacity=".4"/>`
          + [[46, -15], [114, 15]].map(([x, a]) => `<ellipse cx="${x}" cy="72.5" rx="12" ry="6.5" transform="rotate(${a} ${x} 72.5)" fill="#0b0e14"/>`).join("")
          + [[40, 74.5], [52, 70.5], [108, 70.5], [120, 74.5]].map(cam).join("")
          + [[63, 61, 2.8], [97, 61, 2.8], [18, 59, 1.6], [142, 59, 1.6]].map(faint).join("")
          + `<rect x="78" y="55.5" width="4" height="5.5" rx="2" fill="none" stroke="#2c3240" stroke-width=".6" opacity=".55"/>`,
      };
    },
    // VIVE Focus 3: all black; glossy visor with a nose cutout inset in a matte frame, one long slot on top of the
    // frame, a camera at each frame corner, the strap mounts showing on the sides and on top.
    focus3: () => ({
      back: `<rect x="70" y="1" width="20" height="16" rx="2" fill="#1c1f24"/>`
        + `<rect x="1" y="26" width="9" height="30" rx="3" fill="#1c1f24"/><rect x="150" y="26" width="9" height="30" rx="3" fill="#1c1f24"/>`,
      shell: "M30 12H130Q154 12 154 36V54Q154 78 130 78H100Q92 78 88 72Q84 68 80 68Q76 68 72 72Q68 78 60 78H30Q6 78 6 54V36Q6 12 30 12Z",
      plate: "M32 20H128Q146 20 146 38V50Q146 66 128 66H98Q90 66 86 60Q83 56 80 56Q77 56 74 60Q70 66 62 66H32Q14 66 14 50V38Q14 20 32 20Z",
      sheenBox: [14, 20, 132], shellColor: "black", sheen: ".1",
      details: `<path d="M98 21H128Q145 21 145 38V48L116 65H104Z" fill="#fff" opacity=".06"/>`
        + svgPill(80, 16, 46, 2.6, "#0b0d11")
        + [[17, 24], [143, 24], [22, 71], [138, 71]].map(([x, y]) => `<circle cx="${x}" cy="${y}" r="2.4" fill="#3a3f49"/><circle cx="${x}" cy="${y}" r="1" fill="#0b0d11"/>`).join("")
        + svgPill(80, 73.5, 8, 2, "#0b0d11"),
    }),
    // VIVE XR Elite: two large mirrored lenses in dark grey frames, joined by a narrow bridge that holds a grille, a
    // small camera, the round colour camera and the depth sensor at its foot; a tracking camera on the outer edge of
    // each lens.
    xrelite: () => ({
      shell: svgRoundRect(8, 15, 66, 62, 19) + svgRoundRect(86, 15, 66, 62, 19) + svgRoundRect(66, 17, 28, 52, 8),
      plate: svgRoundRect(13, 20, 56, 52, 15) + svgRoundRect(91, 20, 56, 52, 15),
      shellColor: "dark", frontDir: "vertical", sheen: "0",
      back: `<rect x="1" y="36" width="14" height="12" rx="4" fill="#2a2d34"/><rect x="145" y="36" width="14" height="12" rx="4" fill="#2a2d34"/>`,
      details: svgPill(80, 22, 9, 5, "#16181d") + svgCams([[80, 31]], "#16181d", 1.8)
        + `<circle cx="80" cy="43" r="6.2" fill="#2b2e35"/><circle cx="80" cy="43" r="4" fill="#16181d"/><circle cx="80" cy="43" r="2.4" fill="#3d4f66"/><circle cx="79" cy="42" r=".9" fill="#9fb3cc"/>`
        + svgCams([[80, 63]], "#16181d", 1.6) + svgCams([[18, 46], [142, 46]], "#9aa0aa", 1.7),
    }),
    // VIVE Focus Vision: silver grey frame around one glossy black visor with a nose cutout; the two colour cameras at
    // mid-height, a slot on top of the frame, the depth sensor at the nose, tracking cameras on the frame corners, the
    // strap mounts showing on the sides and on top.
    focusvision: () => ({
      back: `<rect x="70" y="1" width="20" height="16" rx="2" fill="#2b2e35"/>`
        + `<rect x="1" y="26" width="9" height="30" rx="3" fill="#2b2e35"/><rect x="150" y="26" width="9" height="30" rx="3" fill="#2b2e35"/>`,
      shell: "M30 12H130Q154 12 154 36V54Q154 78 130 78H100Q92 78 88 72Q84 68 80 68Q76 68 72 72Q68 78 60 78H30Q6 78 6 54V36Q6 12 30 12Z",
      plate: "M32 20H128Q146 20 146 38V50Q146 66 128 66H98Q90 66 86 60Q83 56 80 56Q77 56 74 60Q70 66 62 66H32Q14 66 14 50V38Q14 20 32 20Z",
      sheenBox: [14, 20, 132], sheen: ".16", shellColor: "grey",
      details: svgPill(80, 16, 30, 3, "#2a2d33")
        + [56, 104].map((x) => `<circle cx="${x}" cy="41" r="7.6" fill="#2b2e35"/><circle cx="${x}" cy="41" r="5.2" fill="#0b0d11"/><circle cx="${x}" cy="41" r="3.2" fill="#3d4f66"/><circle cx="${x - 1.2}" cy="39.8" r="1.1" fill="#9fb3cc"/>`).join("")
        + `<circle cx="80" cy="62" r="3.4" fill="#2b2e35"/><circle cx="80" cy="62" r="1.6" fill="#0b0d11"/>`
        + svgCams([[20, 22], [140, 22], [30, 72], [130, 72]], "#2b2e35", 1.8),
    }),
  };
  // Unknown headset: a neutral pill that looks like no brand in particular.
  ARTS.generic = () => ({ shell: [6, 14, 148, 62, 28], plate: [14, 21, 132, 48, 22], details: "" });
  function headsetArt(art, front) {
    const a = (ARTS[art] || ARTS.generic)(front);
    const stops = (FRONTS[front] || FRONTS.dark).map(([o, c]) => `<stop offset="${o}" stop-color="${c}"/>`).join("");
    const [top, bottom] = SHELLS[a.shellColor || "light"];
    const sheen = a.sheen || (front === "gold" || front === "white" ? ".35" : ".08");
    // A box is [x, y, w, h, rx], or an SVG path for shapes a rounded rectangle cannot draw.
    const box = (b, fill) => (typeof b === "string" ? `<path d="${b}" fill="${fill}"/>`
      : `<rect x="${b[0]}" y="${b[1]}" width="${b[2]}" height="${b[3]}" rx="${b[4]}" fill="${fill}"/>`);
    const [px, py, pw] = a.sheenBox || (Array.isArray(a.plate) ? a.plate : [0, 0, 0]);
    // Plate gradient: diagonal by default, top to bottom for mirrored lenses (sky reflection above, black below).
    const dir = a.frontDir === "vertical" ? `x1="0" x2="0" y1="0" y2="1"` : `x1="0" x2="1" y1="0" y2="1"`;
    return `<svg viewBox="0 0 160 90" role="img" aria-hidden="true"><defs>
      <linearGradient id="hmdFront" ${dir}>${stops}</linearGradient>
      <linearGradient id="hmdShell" x1="0" x2="0" y1="0" y2="1"><stop offset="0" stop-color="${top}"/><stop offset="1" stop-color="${bottom}"/></linearGradient></defs>
      ${a.back || ""}${box(a.shell, "url(#hmdShell)")}${box(a.plate, "url(#hmdFront)")}
      <ellipse cx="${px + pw * 0.33}" cy="${py + 13}" rx="${pw * 0.17}" ry="6" fill="#fff" opacity="${sheen}"/>
      ${a.details}</svg>`;
  }

  function renderHeadset() {
    const h = state.headset;
    const mdl = model();
    // NewLink's driver turned off in SteamVR's add-ons (main.js headsetView): SteamVR starts without NewLink.
    const banner = $("driverBanner");
    const off = h.driver === "off" || h.driver === "safe-mode";
    banner.hidden = !off;
    if (off) banner.textContent = t(h.driver === "off" ? "app.driver.off" : "app.driver.safeMode");
    $("hmdName").textContent = mdl.name || h.name || t("app.home.noHeadset");
    const art = $("deviceArt");
    const artKey = (mdl.art || "generic") + "/" + mdl.front;
    if (art.dataset.art !== artKey) { art.innerHTML = headsetArt(mdl.art, mdl.front); art.dataset.art = artKey; }
    const update = $("hmdUpdate");   // the headset's NewLink is older than the one shipped here (headset-update.js)
    update.hidden = !h.appUpdate;
    if (h.appUpdate) update.textContent = t(h.appUpdate.byHand ? "app.home.appUpdate.byHand" : "app.home.appUpdate", h.appUpdate);
    const meta = $("hmdMeta");
    meta.innerHTML = "";
    const add = (label, value) => { const s = el("span", "", label + " "); s.appendChild(el("b", "", value)); meta.appendChild(s); };
    // Sent by the NewLink headset app (any brand, no adb): its Wi-Fi link and how hot it runs.
    const addTelemetry = () => {
      const tl = h.telemetry;
      if (!tl) return;
      if (tl.wifi && !h.connection) add(t("app.home.link"), "Wi-Fi · " + tl.wifi.band + (tl.wifi.rssiDbm ? " · " + tl.wifi.rssiDbm + " dBm" : ""));
      if (tl.thermalStatus !== null && tl.thermalStatus !== undefined) add(t("app.home.heat"), t("app.home.heat." + Math.min(6, tl.thermalStatus)));
    };
    if (h.connection) add(t("app.home.link"), (h.connection === "internet" ? "Internet" : h.connection === "usb" ? t("app.home.link.cable") : h.connection === "hotspot" ? t("app.home.link.hotspot") : "Wi-Fi") + (h.band ? " · " + h.band : ""));
    addTelemetry();
    renderLinkMode(h);
    add("SteamVR", t("app.home.steamvr." + (h.steamvr || "stopped")));
    const batt = Number(h.battery);
    $("battRing").style.strokeDashoffset = String(113.1 * (1 - (Number.isFinite(batt) ? batt : 0) / 100));
    $("battText").textContent = Number.isFinite(batt) ? batt + "%" : "—";
    $("battery").classList.toggle("charging", Number.isFinite(batt) && !!h.charging);   // bolt badge outside the ring (app.css)
    // NewLink's driver does not need the headset to start SteamVR: it waits for it.
    $("steamvrBtn").textContent = t(h.steamvr === "running" ? "app.home.restartSteamVR" : "app.home.launchSteamVR");
    if (h.steamvr !== "running") $("restartBanner").hidden = true;   // the next start takes everything
    const led = document.querySelector("#statusPill .led");
    if (h.live === false) {
      // No headset connected right now: waiting for the headset app, show the last headset seen.
      led.className = "led wait";
      $("statusText").textContent = t(state.pairing ? "app.status.pairing" : "app.status.waiting");
      meta.innerHTML = "";
      if (state.pairing) {
        add(t("app.pair.asking"), state.pairing.name || "-");
        const b = el("button", "btn primary", t("app.pair.enter"));
        b.type = "button";
        b.addEventListener("click", () => openPairing(true));
        meta.appendChild(b);
        return;
      }
      add(t("app.home.lastSeen"), mdl.name || "-");
      add("SteamVR", t("app.home.steamvr." + (h.steamvr || "stopped")));
      return;
    }
    led.className = "led " + (h.streaming || h.desktop ? "on" : h.name ? "wait" : "");
    $("statusText").textContent = t(h.streaming ? "app.status.streaming" : h.desktop ? "app.status.desktop" : h.name ? "app.status.connected" : "app.status.offline");
  }

  // VRPL's update button: looks for a version, then offers it. Nothing is asked of GitHub before a click, and leaving
  // the tab forgets the answer. {step: "idle"|"checking"|"latest"|"available"|"updating", version}
  let loggerUpdate = { step: "idle" };
  const loggerBusy = () => loggerUpdate.step === "updating";
  function renderLoggerUpdate() {
    const b = $("loggerUpdateBtn"), u = loggerUpdate;
    b.hidden = !(state.logger || {}).updatable;
    b.disabled = !["idle", "available"].includes(u.step);
    b.className = "btn" + (u.step === "available" ? " primary" : "");
    b.textContent = t("app.logger.update." + u.step, { v: u.version });
    $("viewerBtn").disabled = loggerBusy();   // it would start the version being replaced
  }
  function setLoggerUpdate(u) { loggerUpdate = u; renderLoggerUpdate(); }
  $("loggerUpdateBtn").addEventListener("click", async () => {
    const found = loggerUpdate;
    if (found.step === "available") {
      if (!(await ask(t((state.logger || {}).running ? "app.logger.update.confirm.running" : "app.logger.update.confirm", { v: found.version })))) return;
      setLoggerUpdate({ step: "updating" });
      const r = await api.loggerUpdate().catch(() => ({}));
      toast(t(r.ok ? "app.logger.update.done" : "app.logger.update.failed", { v: found.version }));
      return setLoggerUpdate(r.ok ? { step: "latest" } : { step: "idle" });
    }
    const asked = { step: "checking" };
    setLoggerUpdate(asked);
    const r = await api.loggerCheckUpdate().catch(() => ({ status: "error" }));
    if (loggerUpdate !== asked) return;   // the tab was left meanwhile
    if (r.status === "available") return setLoggerUpdate({ step: "available", version: r.version });
    if (r.status === "up-to-date") return setLoggerUpdate({ step: "latest" });
    toast(t("app.about.error." + (["rate-limited", "timeout", "network"].includes(r.error) ? r.error : "other")));
    setLoggerUpdate({ step: "idle" });
  });

  // What VRPL collects: its own file says it, and its window changes it too (main.js, watchUserFile).
  function collectRow(lg) {
    const pick = async (mode) => {
      const r = await api.loggerCollect(mode).catch(() => ({}));
      if (r.logger) { state.logger = r.logger; if (page === "logger") renderLogger(); }
      if (!r.ok) toast(t("app.logger.collect.failed"));
    };
    const modes = ["essential", "standard", "full", "custom"].map((v) => ({ v, label: t("app.logger.collect." + v), disabled: !lg.collectable }));
    return row(t("app.logger.collect"), t(lg.collectable ? "app.logger.collect." + lg.collect + ".desc" : "app.logger.collect.old"),
      segmented("", modes, pick, lg.collect));
  }

  function renderLogger() {
    const lg = state.logger || {};
    const meta = $("loggerMeta");
    meta.innerHTML = "";
    const s = el("span", "", t("app.logger.state") + " ");
    s.appendChild(el("b", "", t(lg.running ? "app.logger.running" : "app.logger.stopped")));
    meta.appendChild(s);
    if (lg.version) {
      const v = el("span", "", t("app.about.version") + " ");
      v.appendChild(el("b", "", lg.version));
      meta.appendChild(v);
    }
    renderLoggerUpdate();
    const opts = $("loggerOptions");
    opts.innerHTML = "";
    opts.appendChild(group("", [
      toggle("logger.enabled", t("app.logger.record"), t("app.logger.record.desc")),
      slider("logger.sampleSec", 1, 30, 1, (v) => t("app.logger.sampleSec.value", { n: v }), t("app.logger.sampleSec"), t("app.logger.sampleSec.desc")),
      lg.version && collectRow(lg),
    ]));
    const box = $("loggerTiles");
    box.innerHTML = "";
    const last = lg.lastSession || {};
    const tiles = [
      ["app.logger.sessions", lg.sessions, ""],
      ["app.logger.lastDuration", last.durationMin !== undefined ? (last.durationMin / 60).toFixed(1).replace(".0", "") : undefined, "h"],
      ["app.logger.freezes", last.freezes, ""],
      ["app.logger.crashes", last.crashes, ""],
    ];
    for (const [key, v, unit] of tiles) {
      const tile = el("div", "tile hoverable");
      tile.append(el("div", "label", t(key)));
      const val = el("div", "value", v === undefined ? "—" : String(v));
      if (unit) val.appendChild(el("small", "", unit));
      tile.appendChild(val);
      box.appendChild(tile);
    }
  }

  // ------------------------------------------------------------ Library (src/service/library.js)
  function libraryAct(a) {
    return Promise.resolve(api.library && api.library(a)).then((v) => {
      if (v) setLibrary(v);
      return v;
    }).catch((e) => toast(t("app.toast.error", { msg: e.message || e })));
  }
  // Without the OpenXR runtime (an app built without build-app.ps1 -OpenXR), the Library tab is hidden.
  function setLibrary(v) {
    state.library = v;
    document.querySelector('#nav .tab[data-page="library"]').hidden = v.runtime === false;
    if (page === "library") { if (v.runtime === false) showPage("home"); else renderLibrary(); }
  }
  function renderLibrary() {
    const lib = state.library;
    const box = $("libraryList");
    box.innerHTML = "";
    if (!lib) return;
    const button = (label, fn) => { const b = el("button", "btn subtle", label); b.type = "button"; b.addEventListener("click", fn); return b; };
    if (lib.runtime === false) box.appendChild(el("div", "banner", t("app.library.noRuntime")));
    const rows = lib.games.map((g) => {
      // ⋯: hide or show it in the headset, take it out of the Library, change its image.
      const control = dropdown([
        { v: "hide", label: t(g.hidden ? "app.library.show" : "app.library.hide") },
        { v: "cover", label: t("app.library.cover") },
        g.ownCover ? { v: "cover-reset", label: t("app.library.coverReset") } : null,
        { v: "remove", label: t("app.library.removeGame") },
      ].filter(Boolean), "", t("app.library.options", { name: g.name }), { menu: "⋯", onPick: async (v) => {
        if (v === "hide") return libraryAct({ action: "hide", id: g.id, hidden: !g.hidden });
        if (v === "cover-reset") return libraryAct({ action: "cover-reset", id: g.id });
        if (v === "remove") { if (await ask(t("app.library.removeConfirm", { name: g.name }))) libraryAct({ action: "remove", id: g.id }); return; }
        const r = await libraryAct({ action: "cover", id: g.id });
        if (r && r.coverError) toast(t("app.library.coverError"));
      } });
      const r = row(g.name, g.exe + (g.hidden ? " · " + t("app.library.hidden") : ""), control, { badge: t("app.library.source." + g.source) });
      if (g.hidden) r.classList.add("library-hidden");
      // Its cover (Steam's), or a question mark like in the headset.
      let cover;
      if (g.cover) { cover = el("img", "library-cover"); cover.src = g.cover; cover.alt = ""; }
      else cover = el("div", "library-cover none", "?");
      r.prepend(cover);
      return r;
    });
    if (!rows.length) rows.push(row(t(lib.scanning ? "app.library.scanning" : "app.library.empty"), ""));
    box.appendChild(group(t("app.library.games") + (lib.scanning && lib.games.length ? " · " + t("app.library.scanning") : ""), rows));
    if (lib.folders.length) {
      box.appendChild(group(t("app.library.folders"), lib.folders.map((f) =>
        row(f, "", button(t("app.library.remove"), () => libraryAct({ action: "remove-folder", folder: f }))))));
    }
  }
  $("libAddFolder").addEventListener("click", async () => {
    const v = await libraryAct({ action: "add-folder" });
    if (v && v.added !== undefined) toast(t("app.library.added", { n: v.added }));
  });
  $("libAddGame").addEventListener("click", () => libraryAct({ action: "add-game" }));
  $("libScan").addEventListener("click", () => libraryAct({ action: "scan" }));

  // ------------------------------------------------------------ navigation and global rendering
  function showPage(p) {
    if (p === "library") libraryAct({ action: "get" });
    page = p;
    if (!loggerBusy()) loggerUpdate = { step: "idle" };
    for (const b of document.querySelectorAll("#nav .tab")) {
      if (b.dataset.page === p) b.setAttribute("aria-current", "page"); else b.removeAttribute("aria-current");
    }
    for (const s of document.querySelectorAll(".page")) s.hidden = s.dataset.page !== p;
    $("pageTitle").textContent = t("app.nav." + p);
    renderAll();
  }

  function renderAll() {
    renderGpuBanner();
    for (const e of document.querySelectorAll("[data-i18n]")) e.textContent = e.matches(".sub, .note") ? sentences(t(e.dataset.i18n)) : t(e.dataset.i18n);
    $("pageTitle").textContent = t("app.nav." + page);
    $("demoPill").hidden = !api.demo;
    $("guideBtn").title = t("app.guide.open");
    $("guideBtn").setAttribute("aria-label", t("app.guide.open"));
    renderHeadset();
    if (page === "home") { renderTiles(); renderPresets(); }
    if (page === "settings") renderSettings();
    if (page === "logger") renderLogger();
    if (page === "library") renderLibrary();
    if (guideRefill) guideRefill();   // the guide's Audio step shows the same settings
  }
  // Redraws the getting-started guide's step content, set while that step is open (a var: renderAll can run first).
  var guideRefill = null;

  function applyTheme() {
    // Themes renamed on 2026-11-28: the old "dark" is now "aurora", the old "midnight" is now "dark".
    if (!store.get("themeNames2", false)) {
      const old = store.get("theme", "light");
      if (old === "dark" || old === "midnight") store.set("theme", old === "dark" ? "aurora" : "dark");
      store.set("themeNames2", true);
    }
    document.documentElement.dataset.theme = store.get("theme", "light");
    // Windows' caption buttons over the page take the theme's text colour.
    if (api.setTitleBar) {
      const c = getComputedStyle(document.body).color.match(/\d+/g);
      if (c) api.setTitleBar("#" + c.slice(0, 3).map((n) => Number(n).toString(16).padStart(2, "0")).join(""));
    }
  }

  // ------------------------------------------------------------ i18n
  let lang = "en";
  const names = {};
  async function loadJson(path) { const r = await fetch(path); if (!r.ok) throw new Error(path + ": " + r.status); return r.json(); }
  async function setLanguage(l) {
    lang = LANGS.includes(l) ? l : "en";
    try { L = await loadJson("../../locales/" + lang + ".json"); } catch (_) { L = {}; }
    names[lang] = L;
    document.documentElement.lang = lang;
    store.set("lang", lang);
    if (api.setTrayTexts) api.setTrayTexts({ open: t("app.tray.open"), quit: t("app.close.quit") });
    renderAll();
  }

  // ------------------------------------------------------------ events
  document.getElementById("nav").addEventListener("click", (e) => { const b = e.target.closest(".tab"); if (b) showPage(b.dataset.page); });
  document.getElementById("settingsTabs").addEventListener("click", (e) => {
    const b = e.target.closest("button"); if (!b) return;
    tab = b.dataset.tab; store.set("tab", tab); renderSettings();
    // Devices installed or plugged in since NewLink started show when the tab opens.
    if (tab === "audio") api.getState().then((s) => { state.audio = s.audio; if (page === "settings" && tab === "audio") renderSettings(); }).catch(() => {});
  });
  // Folded or not, kept when NewLink closes.
  const presetFold = $("presetFold");
  presetFold.open = store.get("presetsOpen", true);
  presetFold.addEventListener("toggle", renderPresets);
  presetFold.querySelector("summary").addEventListener("click", () => store.set("presetsOpen", !presetFold.open));
  $("bodySwitch").addEventListener("change", (e) => apply({ "lab.bodyTracking": e.target.checked }));
  $("bodyQuick").addEventListener("click", (e) => {
    const b = e.target.closest("button"); if (!b) return;
    const want = QUICK[b.dataset.quick], ch = {};
    for (const n of Object.keys(BODY)) ch["bodyPoints." + n] = want.includes(n);
    apply(ch);
  });
  // An action that did not work says so (the reason goes to the session log).
  const notYet = (r) => {
    if (!r || r.ok !== false) return false;
    toast(t(r.reason === "no-headset" ? "app.toast.noHeadset" : "app.toast.notYet"));
    return true;
  };
  $("steamvrBtn").addEventListener("click", async () => {
    const btn = $("steamvrBtn");
    if (btn.dataset.busy) return;   // a restart takes up to 20 s: a second click would start a second one
    btn.dataset.busy = "1";
    try { await launchSteamVR(); } catch (e) { toast(t("app.toast.error", { msg: e.message || e })); } finally { delete btn.dataset.busy; }
  });
  async function launchSteamVR() {
    let r = await api.launchSteamVR();
    // Steam still believes SteamVR runs (a Steam bug): it ignores the request until Steam restarts.
    // With the auto relaunch option on, Steam restarts without asking, unless a Steam game would be closed.
    if (r && r.reason === "steam-stuck") {
      const auto = get("steamvr.autoRestartSteam") && !r.gameRunning;
      if (!auto && !(await ask(t("app.steamvr.stuck")))) return;
      toast(t("app.steamvr.restartingSteam"));
      r = await api.launchSteamVR({ restartSteam: true });
    }
    if (r && r.reason && r.reason.startsWith("steam-")) return toast(t("app.steamvr.steamFailed"));
    if (r && (r.reason === "driver-off" || r.reason === "driver-safe-mode")) return toast(t(r.reason === "driver-off" ? "app.driver.off" : "app.driver.safeMode"));
    if (!notYet(r)) toast(t(r && r.restarted ? "app.toast.steamvrRestarted" : "app.toast.steamvr"));
  }
  $("viewerBtn").addEventListener("click", async () => {
    const r = await api.openViewer();
    if (r && r.opened === false) toast(t(r.reason === "demo" ? "app.logger.demo" : r.reason === "not-installed" ? "app.logger.notInstalled" : "app.logger.notRunning"));
  });
  $("sessionsFolderBtn").addEventListener("click", async () => {
    const r = await api.openSessionsFolder();
    if (r && r.opened === false) toast(t(r.reason === "demo" ? "app.logger.folderDemo" : "app.logger.folderFailed"));
  });
  // Pointer-following highlight on buttons and cards (hover feedback of headset interfaces).
  document.addEventListener("pointermove", (e) => {
    const target = e.target.closest && e.target.closest(".btn, .hoverable");
    if (!target) return;
    const r = target.getBoundingClientRect();
    target.style.setProperty("--mx", (e.clientX - r.left) + "px");
    target.style.setProperty("--my", (e.clientY - r.top) + "px");
  });
  window.addEventListener("resize", () => { if (page === "home") renderTiles(); });

  api.on("stats", (s) => {
    state.stats = s;
    for (const k of Object.keys(history)) { if (Number.isFinite(s[k])) { history[k].push(s[k]); if (history[k].length > 60) history[k].shift(); } }
    if (page === "home") renderTiles();
  });
  api.on("headset", (h) => {
    const links = (x) => JSON.stringify([(x || {}).remote, (x || {}).hotspot]), were = links(state.headset);
    state.headset = h; renderHeadset(); if (page === "home") renderTiles();
    if (page === "settings" && tab === "general" && links(h) !== were) renderSettings();
  });
  api.on("logger", (lg) => { state.logger = lg; if (page === "logger") renderLogger(); });
  api.on("library", setLibrary);
  // Closing the window: close or restart NewLink; while SteamVR streams through NewLink's driver, also whether the
  // stream stops (close everything) or goes on (only the app).
  api.on("close-request", (req) => {
    const box = $("closeDialog");
    if (!box.hidden) return;
    const streaming = !req || req.streaming !== false;
    $("closeAll").hidden = !streaming;
    $("closeBody").textContent = t(streaming ? "app.close.body" : "app.close.body.idle");
    $("closeAppOnlyTitle").textContent = t(streaming ? "app.close.appOnly" : "app.close.quit");
    $("closeAppOnlyDesc").textContent = t(streaming ? "app.close.appOnly.desc" : "app.close.quit.desc");
    $("closeRestartDesc").textContent = t(streaming ? "app.close.restart.desc" : "app.close.restart.idle.desc");
    box.hidden = false;
    $("closeAppOnly").focus();
  });
  function answerClose(choice) {
    const box = $("closeDialog");
    if (!choice) { box.hidden = true; return; }
    for (const b of box.querySelectorAll("button")) b.disabled = true;
    Promise.resolve(api.closeApp ? api.closeApp(choice) : null)
      .catch((e) => toast(t("app.toast.error", { msg: e.message || e })))
      .finally(() => { for (const b of box.querySelectorAll("button")) b.disabled = false; box.hidden = true; });
  }
  $("closeAll").addEventListener("click", () => answerClose("all"));
  $("closeAppOnly").addEventListener("click", () => answerClose("app"));
  $("closeRestart").addEventListener("click", () => answerClose("restart"));
  $("closeCancel").addEventListener("click", () => answerClose(null));
  $("closeDialog").addEventListener("keydown", (e) => { if (e.key === "Escape") answerClose(null); });
  // Pairing: a headset that is not paired yet shows a 6-digit code; the user types it here once.
  let pairDismissed = false;
  function openPairing(force) {
    const box = $("pairDialog"), req = state.pairing;
    if (!req) { box.hidden = true; return; }
    if (pairDismissed && !force) return;
    pairDismissed = false;
    $("pairBody").textContent = t(req.internet ? "app.pair.body.internet" : "app.pair.body", { name: req.name || "?" });
    $("pairCode").setAttribute("aria-label", t("app.pair.code"));
    const err = $("pairError");
    err.hidden = req.state !== "wrong" && req.state !== "new-code";
    err.textContent = req.state === "wrong" ? t("app.pair.wrong", { tries: req.tries }) : req.state === "new-code" ? t("app.pair.newCode") : "";
    $("pairOk").disabled = false;
    if (box.hidden) { $("pairCode").value = ""; box.hidden = false; }
    else if (req.state !== "code") $("pairCode").value = "";
    $("pairCode").focus();
  }
  $("pairForm").addEventListener("submit", async (ev) => {
    ev.preventDefault();
    const code = $("pairCode").value.replace(/\s+/g, "");
    if (!/^\d{6}$/.test(code)) {
      $("pairError").textContent = t("app.pair.malformed");
      $("pairError").hidden = false;
      return;
    }
    $("pairOk").disabled = true;
    try {
      const r = await api.pairCode(code);
      if (!r || !r.ok) { $("pairDialog").hidden = true; toast(t("app.pair.gone")); }
    } catch (e) { toast(t("app.toast.error", { msg: e.message || e })); $("pairOk").disabled = false; }
  });
  $("pairLater").addEventListener("click", () => { pairDismissed = true; $("pairDialog").hidden = true; renderHeadset(); });
  $("pairDialog").addEventListener("keydown", (e) => { if (e.key === "Escape") $("pairLater").click(); });
  api.on("pairing", (p) => {
    state.pairing = p.request;
    if (p.state === "paired" || p.state === "ended") pairDismissed = false;   // "Later" was for that request only
    if (p.state === "paired") { $("pairDialog").hidden = true; toast(t("app.pair.done", { name: p.name || "" })); }
    else if (p.state === "ended") $("pairDialog").hidden = true;
    else openPairing(p.state === "new-code");
    renderHeadset();
  });
  // Another headset connected: its own profile replaced the settings shown.
  api.on("settings", (s) => { state.settings = s; renderAll(); });
  // What the driver sends to the headset now (written by it once SteamVR runs).
  api.on("audio-sources", (capturing) => {
    state.audio = Object.assign({}, state.audio, { capturing });
    if (page === "settings" && tab === "audio") renderSettings();
  });
  api.on("profiles", (p) => {
    const before = JSON.stringify(state.profiles);
    state.profiles = p;
    if (page === "settings" && JSON.stringify(p) !== before) renderSettings();
  });

  // ------------------------------------------------------------ start
  (async function start() {
    applyTheme();
    // The "auto" theme follows Windows: the caption buttons too.
    window.matchMedia("(prefers-color-scheme: dark)").addEventListener("change", applyTheme);
    try { EN = await loadJson("../../locales/en.json"); } catch (_) { EN = {}; }
    names.en = EN;
    await Promise.all(LANGS.filter((l) => l !== "en").map(async (l) => { try { names[l] = await loadJson("../../locales/" + l + ".json"); } catch (_) { names[l] = {}; } }));
    try { presetData = await loadJson("../../presets.json"); } catch (_) { presetData = null; }
    state = await api.getState();
    const nav = (navigator.language || "en").toLowerCase();
    // One locale per base language: "pt-PT" gets pt-BR, every Chinese variant gets zh-CN.
    const auto = LANGS.find((l) => l.toLowerCase().split("-")[0] === nav.split("-")[0]) || "en";
    await setLanguage(store.get("lang", auto));
    showPage(store.get("page", "home"));
    libraryAct({ action: "get" });   // shows or hides the Library tab
    if (state.pairing) openPairing(true);
    // In the background, for the home screen's hybrid graphics warning (renderGpuBanner). The check takes several
    // seconds of PowerShell: not at every start once the warning is hidden or the PC was found without hybrid graphics
    // (the Diagnostics tab still runs it when opened).
    if (!store.get("diagIgnored", []).includes("hybridGpu") && Date.now() - store.get("gpuCleanAt", 0) > 7 * 86400e3) runDiagnostics();
    // First start after a fresh install: the getting-started guide, which ends with the performance analysis;
    // otherwise the analysis alone is offered once.
    if (GUIDE.shouldShow(state.settings)) openGuide(); else offerPerformance();
    window.addEventListener("beforeunload", () => store.set("page", page));
  })();
})();
