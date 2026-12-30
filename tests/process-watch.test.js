"use strict";
const assert = require("assert");
const { ProcessWatch, parseTasklist, SEEN_MS, UNSEEN_MS } = require("../src/service/process-watch");

function setup(running) {
  const s = { running: new Map(running), lists: 0, t: 0, driver: false, fails: false };
  s.watch = new ProcessWatch({ list: async () => { s.lists++; return s.fails ? null : new Map(s.running); }, driverUp: () => s.driver,
    alive: (pid) => [...s.running.values()].includes(pid), now: () => s.t });
  s.look = async (ms) => { s.t += ms; return [...(await s.watch.look())].sort(); };
  return s;
}

module.exports = [
  ["reads tasklist's lines, not its message when nothing is found", () => {
    assert.deepStrictEqual([...parseTasklist('"VRServer.exe","584","Console","1","339 600 Ko"\r\n"vrmonitor.exe","9","Console","1","1 Ko"\r\n')],
      [["vrserver.exe", 584], ["vrmonitor.exe", 9]]);
    assert.strictEqual(parseTasklist("Information : aucune tâche en service ne correspond aux critères spécifiés.\r\n").size, 0);
  }],
  ["lists the processes rarely while SteamVR runs, and sees at once that it closed", async () => {
    const s = setup([["vrserver.exe", 5]]);
    for (let i = 0; i < 7; i++) assert.deepStrictEqual(await s.look(4000), ["vrserver.exe"]);
    assert.strictEqual(s.lists, 1);
    s.running = new Map();
    assert.deepStrictEqual(await s.look(4000), []);
    assert.strictEqual(s.lists, 2);
  }],
  ["sees SteamVR restarted between two looks", async () => {
    const s = setup([["vrserver.exe", 5]]);
    await s.look(0);
    s.running = new Map([["vrserver.exe", 6]]);
    assert.deepStrictEqual(await s.look(4000), ["vrserver.exe"]);
  }],
  ["sees SteamVR start: at once through the driver, else within 10 s", async () => {
    const s = setup([]);
    await s.look(0);
    s.running = new Map([["vrserver.exe", 5]]);
    assert.deepStrictEqual(await s.look(4000), []);
    s.driver = true;
    assert.deepStrictEqual(await s.look(4000), ["vrserver.exe"]);
    const byHand = setup([]);
    await byHand.look(0);
    byHand.running = new Map([["vrserver.exe", 5]]);
    assert.deepStrictEqual(await byHand.look(UNSEEN_MS), ["vrserver.exe"]);
  }],
  ["sees the logger start, and a list that fails is not SteamVR closed", async () => {
    const s = setup([["vrserver.exe", 5]]);
    await s.look(0);
    s.running.set("vrperformancelogger.exe", 7);
    assert.deepStrictEqual(await s.look(SEEN_MS), ["vrperformancelogger.exe", "vrserver.exe"]);
    s.fails = true;
    assert.deepStrictEqual(await s.look(SEEN_MS), ["vrperformancelogger.exe", "vrserver.exe"]);
  }],
];
