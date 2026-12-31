"use strict";
// Live numbers for the home tiles, while NewLink's headset app is connected:
//   fps         frames the headset shows per second while it streams (its telemetry, once a second)
//   latencyMs   network round trip to the headset (ping to the address its control channel comes from)
//   bitrateMbps video the headset receives (its telemetry)
//   gpu         GPU usage in %, from nvidia-smi when present
const { execFile } = require("child_process");

const run = (file, args, timeoutMs = 4000) => new Promise((resolve) =>
  execFile(file, args, { windowsHide: true, timeout: timeoutMs, maxBuffer: 1 << 20 }, (err, out) => resolve(err ? "" : String(out))));

/** Round trip in ms from one `ping -n 1` reply (any Windows language: "=12 ms", "=12ms", "<1ms"). */
function parsePing(out) {
  const m = /TTL=\d+/i.test(out) && /[=<]\s?(\d+)\s?ms/i.exec(out);
  return m ? Number(m[1]) : NaN;
}

/** Frame rate and received bitrate from the headset app's telemetry (headset-control.js decodeTelemetry). */
function fromTelemetry(t) {
  if (!t) return { fps: NaN, bitrateMbps: NaN };
  const num = (v) => (Number.isFinite(v) ? v : NaN);
  return { fps: t.streaming ? num(t.fpsShown) : NaN, bitrateMbps: t.streaming ? num(t.networkMbps) : NaN };
}

class LiveStats {
  /**
   * @param {object} o {onUpdate(stats), headset: () => ({address, telemetry}) or null, measureMs: () => time between two
   * measures of the latency and GPU usage now: each starts two programs (0.2 s of processor time), felt in a game}
   */
  constructor(o = {}) {
    this.onUpdate = o.onUpdate || (() => {});
    this.headset = o.headset || (() => null);
    this.measureMs = o.measureMs || (() => 0);
    this.run = o.run || run;
    this.measuredAt = -Infinity;
    this.stats = { fps: NaN, latencyMs: NaN, bitrateMbps: NaN, gpu: NaN };
    this.timer = null;
    this.busy = false;
    this.hasNvidiaSmi = null;
  }

  async readGpu() {
    if (this.hasNvidiaSmi === false) return NaN;
    const out = await this.run("nvidia-smi", ["--query-gpu=utilization.gpu", "--format=csv,noheader,nounits"]);
    if (this.hasNvidiaSmi === null) this.hasNvidiaSmi = out !== "";   // one slow answer later does not end it
    const v = parseFloat(out);
    return Number.isFinite(v) ? v : NaN;
  }

  async tick() {
    if (this.busy) return;
    this.busy = true;
    try {
      const h = this.headset() || {};
      const ip = /^\d{1,3}(\.\d{1,3}){3}$/.test(h.address || "") && !h.address.startsWith("127.") ? h.address : null;   // 127.: remote-link.js, not the headset
      let { latencyMs: ping, gpu } = this.stats;
      const every = this.measureMs();
      if (Number.isFinite(every) && Date.now() - this.measuredAt >= every - 100) {   // timers come a little early or late
        this.measuredAt = Date.now();
        [ping, gpu] = await Promise.all([
          ip ? this.run("ping", ["-n", "1", "-w", "1000", ip], 3000).then(parsePing) : NaN,
          this.readGpu(),
        ]);
      }
      this.stats = Object.assign({ latencyMs: ping, gpu }, fromTelemetry(h.telemetry));
      this.onUpdate(Object.assign({}, this.stats));
    } finally { this.busy = false; }
  }

  start(intervalMs = 2000) {
    if (this.timer) return;
    this.timer = setInterval(() => this.tick().catch(() => {}), intervalMs);
    this.tick().catch(() => {});
  }

  stop() {
    if (this.timer) clearInterval(this.timer);
    this.timer = null;
    this.stats = { fps: NaN, latencyMs: NaN, bitrateMbps: NaN, gpu: NaN };
  }
}

module.exports = { LiveStats, parsePing, fromTelemetry };
