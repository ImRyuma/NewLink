"use strict";
// Lets headsets call NewLink through Windows Firewall (remote-link.js), when the user asks for it: Windows shows its own
// administrator prompt. Needed on networks Windows calls public, as a connection it shares (ICS) usually is, and after
// Windows' question at the first start was refused, which leaves rules that block the program.
const { execFile } = require("child_process");

const quote = (s) => "'" + String(s).replace(/'/g, "''") + "'";

/** What runs as administrator: `exe` may be called on TCP `port`, on every network. Only this program's rules change. */
function script(exe, port) {
  return `$ErrorActionPreference = 'Stop'
$exe = ${quote(exe)}
Get-NetFirewallApplicationFilter -Program $exe -ErrorAction SilentlyContinue | Get-NetFirewallRule |
  Where-Object { $_.Direction -eq 'Inbound' -and ($_.Action -eq 'Block' -or $_.DisplayName -eq 'NewLink headset') } | Remove-NetFirewallRule
$null = New-NetFirewallRule -DisplayName 'NewLink headset' -Direction Inbound -Action Allow -Program $exe -Protocol TCP -LocalPort ${Number(port)} -Profile Any`;
}

const encoded = (s) => Buffer.from(s, "utf16le").toString("base64");

/** True once the rule is there; false when the user refused the prompt or Windows did. */
function allow(exe, port, run = execFile) {
  const outer = `$p = Start-Process powershell.exe -Verb RunAs -WindowStyle Hidden -Wait -PassThru -ArgumentList '-NoProfile -NonInteractive -EncodedCommand ${encoded(script(exe, port))}'
exit $p.ExitCode`;
  return new Promise((resolve) => run("powershell.exe", ["-NoProfile", "-NonInteractive", "-EncodedCommand", encoded("$ErrorActionPreference = 'Stop'\n" + outer)],
    { windowsHide: true, timeout: 180000 }, (e) => resolve(!e)));
}

module.exports = { allow, script };
