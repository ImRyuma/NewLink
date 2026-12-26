"use strict";
// VB-Audio Virtual Cable that the user keeps disabled in Windows: turned on while a headset is connected, and off again
// afterwards (settings.engine.cableOnDemand, on unless turned off). Windows' audio service does it for any user, without administrator rights
// (stream/desktop/cable_switch.cpp, which refuses any other device).
const fs = require("fs");
const { readJsonFile, writeJsonFile } = require("../config/store");

const NAME = "VB-Audio Virtual Cable";
const OFF_DELAY_MS = 30000;   // a Wi-Fi drop, a headset taken off for a moment or SteamVR restarting change nothing

/**
 * What to turn on: {ids: endpoints, output: the name the microphone plays into}, or null. `active`: names of the active
 * {outputs, inputs}; `disabled`: [{kind: "R" or "C", guid, name}]; `cable`: the virtual cable already found, if any.
 * Null when another cable works, or when one side is neither active nor disabled (unplugged, removed).
 */
function pickDisabledCable({ outputs, inputs, disabled, cable }) {
  if (cable && cable !== NAME) return null;
  const ids = [];
  // The 16-channel variant is another output of the same cable: only "CABLE Input" is wanted.
  const side = (active, kind, prefix, flow) => {
    const on = active.find((n) => n.includes(NAME));
    if (on) return on;
    const d = disabled.find((x) => x.kind === kind && x.name.startsWith(prefix) && x.name.includes(NAME));
    if (d) ids.push(`{0.0.${flow}.00000000}.${d.guid}`);
    return d && d.name;
  };
  const output = side(outputs, "R", "CABLE Input", 0), input = side(inputs, "C", "CABLE Output", 1);
  return output && input && ids.length ? { ids, output } : null;
}

class CableOnDemand {
  /**
   * o.file: remembers what NewLink turned on, through a crash or a reboot; o.find(): pickDisabledCable's answer now;
   * o.run(on, ids, defaults): switches them, gives what it printed, rejects when Windows refuses; o.onChange(): `output` or `failed` changed.
   */
  constructor(o) {
    this.o = Object.assign({ log: () => {}, onChange: () => {}, delayMs: OFF_DELAY_MS }, o);
    const v = readJsonFile(o.file).value;
    // The default devices the cable was when NewLink turned it off (cable_switch.h, HeldDefaults): given back with it.
    this.defaults = v && Number.isInteger(v.defaults) ? v.defaults : 0;
    this.held = v && Array.isArray(v.ids) && v.ids.length && v.ids.every((i) => typeof i === "string") && typeof v.output === "string" ? v : null;
    this.active = false;   // what is held was turned on (or checked) by this run of NewLink
    this.failed = false;
    this.wanted = false;
    this.timer = null;
    this.ready = Promise.resolve();   // settles once the last switch is over; never rejects
  }
  /** Output the microphone must play into while the cable is on because of NewLink, else "". */
  get output() { return this.held && this.active ? this.held.output : ""; }

  /** wanted: a headset is connected and the option is on. */
  sync(wanted) {
    this.wanted = wanted;
    if (wanted) {
      clearTimeout(this.timer);
      this.timer = null;
      this.queue(() => this.turnOn());   // even if on: it may be on its way off
    } else if (this.held || this.active || this.failed) {
      if (!this.timer) this.timer = setTimeout(() => { this.timer = null; this.release(); }, this.o.delayMs);
    }
    return this.ready;
  }
  /** Turns it off again now (NewLink closes). */
  release() {
    clearTimeout(this.timer);
    this.timer = null;
    this.wanted = false;
    return this.queue(() => this.turnOff());
  }

  queue(step) {
    this.ready = this.ready.then(step).catch((e) => this.o.log({ kind: "error", where: "cable", message: String(e && e.message || e) }));
    return this.ready;
  }
  set(held, active, failed = false) {
    if (held && held !== this.held) writeJsonFile(this.o.file, Object.assign({}, held, { defaults: this.defaults }));
    else if (!held && this.held) {
      if (this.defaults) writeJsonFile(this.o.file, { defaults: this.defaults });
      else fs.rmSync(this.o.file, { force: true });
    }
    Object.assign(this, { held, active, failed });
    this.o.onChange();
  }
  async turnOn() {
    if (this.active || !this.wanted) return;
    // Left on by a crash or a reboot: checked again, and still NewLink's to turn off.
    const target = this.held || await this.o.find();
    if (!target || !this.wanted) return;
    this.set(target, false);   // on the disk before anything changes in Windows
    try {
      await this.o.run(true, target.ids, this.defaults);
      this.set(target, true);
      this.o.log({ kind: "cable", on: true });
    } catch (e) {
      this.o.log({ kind: "cable", on: true, error: String(e && e.message || e) });
      await this.turnOff();   // one side may have been turned on
      this.set(this.held, false, true);
    }
  }
  async turnOff() {
    if (this.wanted && this.active) return;   // the headset came back meanwhile
    if (this.held) {
      try {
        const said = /cable: default (\d+)/.exec(await this.o.run(false, this.held.ids, 0) || "");
        // A crash or a refusal in between: it may not have had them back yet, so what was known stays.
        if (said && this.active) this.defaults = Number(said[1]);
      }
      catch (e) { this.o.log({ kind: "cable", on: false, error: String(e && e.message || e) }); return; }   // still held: tried again later
      this.o.log({ kind: "cable", on: false });
    }
    this.set(null, false);
  }
}

module.exports = { pickDisabledCable, CableOnDemand };
