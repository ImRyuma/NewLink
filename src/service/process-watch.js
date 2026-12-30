"use strict";
// Which of SteamVR's server and the logger run, asked every 4 s for as long as NewLink is open. Listing Windows'
// processes (tasklist) costs about a second of processor time, felt in a game limited by it (measured 2026-12-30: 18 % of
// a core for NewLink alone): the processes found are only checked by their id, and listed again when one ended, when
// NewLink's driver says SteamVR started, or after a while.
const SEEN_MS = 30000;      // SteamVR found: only the logger can be missed
const UNSEEN_MS = 10000;    // SteamVR started by hand without NewLink's driver

/** True while a process with this id runs. */
function alive(pid) { try { process.kill(pid, 0); return true; } catch (e) { return e.code === "EPERM"; } }

/** Name (lower case) -> id of each line of `tasklist /FO CSV /NH`. */
function parseTasklist(out) {
  return new Map([...String(out).matchAll(/^"([^"]+)","(\d+)"/gm)].map((m) => [m[1].toLowerCase(), Number(m[2])]));
}

class ProcessWatch {
  /** o.list(): Promise of a Map (parseTasklist), null when it failed; o.driverUp(): NewLink's driver runs in SteamVR. */
  constructor(o) {
    this.o = Object.assign({ driverUp: () => false, alive, now: Date.now }, o);
    this.found = new Map();
    this.at = -Infinity;
  }

  /** Names of those that run. */
  async look() {
    let ended = false;
    for (const [name, pid] of this.found) if (!this.o.alive(pid)) { this.found.delete(name); ended = true; }
    const up = this.found.has("vrserver.exe");
    const now = this.o.now();
    if (ended || (!up && this.o.driverUp()) || now - this.at >= (up ? SEEN_MS : UNSEEN_MS)) {
      const l = await this.o.list();
      if (l) { this.found = l; this.at = now; }   // failed or timed out: not "SteamVR closed"
    }
    return new Set(this.found.keys());
  }
}

module.exports = { ProcessWatch, parseTasklist, SEEN_MS, UNSEEN_MS };
