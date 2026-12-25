"use strict";
// Wi-Fi made by this PC for the headset, without a router: Windows' own mobile hotspot, turned on and off by NewLink (no
// administrator rights). Its name and password are the ones Windows keeps (Settings > Network > Mobile hotspot). The
// headset joins it like any Wi-Fi and hears this PC there (headset-control.js announces on every network).
const { execFile } = require("child_process");

const PREFIX = "192.168.137.";   // the addresses Windows gives on its hotspot

const SCRIPT = `
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.Encoding]::UTF8
Add-Type -AssemblyName System.Runtime.WindowsRuntime
$null = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager,Windows.Networking.NetworkOperators,ContentType=WindowsRuntime]
$null = [Windows.Networking.Connectivity.NetworkInformation,Windows.Networking.Connectivity,ContentType=WindowsRuntime]
$T = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager]
$N = [Windows.Networking.Connectivity.NetworkInformation]
$asTask = [WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 }
function Wait-Action($a) { [void]($asTask | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' })[0].Invoke($null, @($a)).Wait(15000) }
function Wait-Result($a) {
  $m = ($asTask | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation\`1' })[0]
  $t = $m.MakeGenericMethod([Windows.Networking.NetworkOperators.NetworkOperatorTetheringOperationResult]).Invoke($null, @($a))
  if (-not $t.Wait(20000)) { throw 'timeout' }
  $t.Result
}
# The connection it shares: the Internet one, else any (the headset only needs the PC).
$p = $N::GetInternetConnectionProfile()
$viaWifi = [bool]($p -and $p.IsWlanConnectionProfile)
if (-not $p) { $p = $N::GetConnectionProfiles() | Where-Object { $T::GetTetheringCapabilityFromConnectionProfile($_) -eq 'Enabled' } | Select-Object -First 1 }
if (-not $p) { throw 'no connection to share' }
$m = $T::CreateFromConnectionProfile($p)
$c = $m.GetCurrentAccessPointConfiguration()
`;
const START = SCRIPT + `
$band = [int]$c.Band
$was = [string]$m.TetheringOperationalState
$status = 'Success'
if ($was -ne 'On') {
  if ($band -ne 2 -and $c.IsBandSupported(2)) { $c.Band = 2; Wait-Action ($m.ConfigureAccessPointAsync($c)) }
  $status = [string](Wait-Result ($m.StartTetheringAsync())).Status
}
# Windows turns an unused hotspot off after a few minutes: not while NewLink wants it.
$idle = $false
try { $idle = $T::IsNoConnectionsTimeoutEnabled(); if ($idle) { $T::DisableNoConnectionsTimeout() } } catch { }
ConvertTo-Json -Compress @{ status = $status; ours = ($was -ne 'On'); band = $band; idle = $idle; viaWifi = $viaWifi; ssid = $c.Ssid; password = $c.Passphrase }
`;
const stopScript = (s) => SCRIPT + `
${s.idle ? "try { $T::EnableNoConnectionsTimeout() } catch { }" : ""}
${s.ours ? `[void](Wait-Result ($m.StopTetheringAsync()))
if ([int]$c.Band -ne ${Number(s.band)}) { $c.Band = ${Number(s.band)}; Wait-Action ($m.ConfigureAccessPointAsync($c)) }` : ""}
'{}'
`;

const powershell = (script) => new Promise((resolve, reject) =>
  execFile("powershell.exe", ["-NoProfile", "-NonInteractive", "-EncodedCommand", Buffer.from(script, "utf16le").toString("base64")],
    { windowsHide: true, timeout: 50000 }, (e, out, err) => (e ? reject(new Error(String(err || e.message).split("\n")[0].slice(0, 200))) : resolve(out))));

class Hotspot {
  /** o.onChange(status), o.log(entry), o.run(script): PowerShell (tests). */
  constructor(o = {}) {
    this.o = Object.assign({ onChange: () => {}, log: () => {}, run: powershell }, o);
    this.status = null;     // {state: "starting" | "on" | "wifi-off" | "error", ssid, password, viaWifi}, null when off
    this.kept = null;       // what Windows had before, put back by set(false)
    this.queue = Promise.resolve();
  }

  /** Turns the hotspot on or off, after what is already under way. */
  set(on) { return (this.queue = this.queue.then(() => (on ? this.start() : this.stop()))); }

  async start() {
    if (!this.status || this.status.state !== "on") this.change({ state: "starting" });
    try {
      const r = JSON.parse((await this.o.run(START)).trim());
      // Kept from the first start: a later one (after sleep) finds NewLink's own settings.
      if (!this.kept) this.kept = { ours: r.ours, band: r.band, idle: r.idle };
      if (r.status === "Success") this.change({ state: "on", ssid: r.ssid, password: r.password, viaWifi: r.viaWifi });
      else this.change({ state: r.status === "WiFiDeviceOff" ? "wifi-off" : "error" }, r.status);
    } catch (e) { this.change({ state: "error" }, e.message); }
  }

  async stop() {
    const kept = this.kept;
    this.kept = null;
    this.change(null);
    if (!kept) return;
    try { await this.o.run(stopScript(kept)); } catch (e) { this.o.log({ kind: "hotspot", state: "stop-failed", error: e.message }); }
  }

  change(status, error) {
    this.status = status;
    this.o.log({ kind: "hotspot", state: status ? status.state : "off", error });   // never the name nor the password
    this.o.onChange(status);
  }
}

module.exports = { Hotspot, PREFIX };
