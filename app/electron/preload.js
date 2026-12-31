"use strict";
// Bridge between the interface and the main process: the page only gets these functions, no Node.js access.
const { contextBridge, ipcRenderer } = require("electron");

const call = (channel) => (arg) => ipcRenderer.invoke("newlink:" + channel, arg);
contextBridge.exposeInMainWorld("newlink", {
  demo: false,
  getState: call("get-state"),
  allowFirewall: call("allow-firewall"),
  setSettings: call("set-settings"),
  checkUpdate: call("check-update"),
  openViewer: call("open-viewer"),
  openSessionsFolder: call("open-sessions-folder"),
  diagnostics: call("diagnostics"),
  diagnosticsReport: call("diagnostics-report"),
  performance: call("performance"),
  performanceRun: call("performance-run"),
  openExternal: call("open-external"),
  loggerCheckUpdate: call("logger-check-update"),
  loggerUpdate: call("logger-update"),
  loggerCollect: call("logger-collect"),
  launchSteamVR: call("launch-steamvr"),
  library: call("library"),
  installVrcft: call("install-vrcft"),
  viewProfile: call("view-profile"),
  setLinkMode: call("set-link-mode"),
  renameHeadset: call("rename-headset"),
  mergeHeadsets: call("merge-headsets"),
  forgetHeadset: call("forget-headset"),
  moveHeadset: call("move-headset"),
  pairCode: call("pair-code"),
  unpairHeadset: call("unpair-headset"),
  closeApp: call("close-app"),
  setStartWithWindows: call("start-with-windows"),
  setTitleBar: call("title-bar"),
  setTrayTexts: call("tray-texts"),
  on(event, cb) {
    if (!["headset", "stats", "logger", "settings", "profiles", "pairing", "audio-sources", "close-request", "performance-progress", "library"].includes(event)) return;
    ipcRenderer.on("newlink:" + event, (_e, data) => cb(data));
  },
});
