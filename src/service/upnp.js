"use strict";
// Opens one TCP port on the home router with UPnP IGD, for the remote connection (remote-link.js). Only used once the
// user turned remote access on; the opening is taken back when it is turned off or NewLink closes, and lapses by itself
// (LEASE_SEC) if NewLink dies.
const dgram = require("dgram");
const http = require("http");
const net = require("net");
const os = require("os");

const LEASE_SEC = 3600;
const SERVICES = /<serviceType>\s*(urn:schemas-upnp-org:service:WAN(?:IP|PPP)Connection:\d)\s*<\/serviceType>/;

/** An IPv4 address of a home network, not one of the Internet (100.64/10: the operator shares one between customers). */
function isPrivate(ip) {
  if (net.isIP(ip) !== 4) return true;
  const [a, b] = ip.split(".").map(Number);
  return a === 0 || a === 10 || a === 127 || a >= 224 || (a === 192 && b === 168) || (a === 172 && b >= 16 && b < 32) ||
    (a === 169 && b === 254) || (a === 100 && b >= 64 && b < 128);
}

/** The router's connection service in its description: {type, url}, or null. The url stays on the router itself. */
function parseGateway(xml, location) {
  for (const s of String(xml).match(/<service>[\s\S]*?<\/service>/g) || []) {
    const type = SERVICES.exec(s), url = /<controlURL>\s*([^<]+?)\s*<\/controlURL>/.exec(s);
    if (!type || !url) continue;
    const u = new URL(url[1], location);
    if (u.protocol === "http:" && u.hostname === new URL(location).hostname) return { type: type[1], url: u.href };
  }
  return null;
}

function request(url, options = {}, body = null) {
  return new Promise((resolve, reject) => {
    const r = http.request(url, Object.assign({ timeout: 4000 }, options), (res) => {
      let text = "";
      res.setEncoding("utf8");
      res.on("data", (d) => { text += d; if (text.length > 1 << 19) r.destroy(new Error("answer too long")); });
      res.on("end", () => resolve({ status: res.statusCode, text }));
    });
    r.on("timeout", () => r.destroy(new Error("timeout")));
    r.on("error", reject);
    r.end(body);
  });
}

async function soap(gw, action, args = {}) {
  const inner = Object.entries(args).map(([k, v]) => `<${k}>${v}</${k}>`).join("");
  const body = `<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" ` +
    `s:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:${action} xmlns:u="${gw.type}">${inner}</u:${action}></s:Body></s:Envelope>`;
  const r = await request(gw.url, { method: "POST", headers: { "Content-Type": "text/xml; charset=\"utf-8\"",
    SOAPAction: `"${gw.type}#${action}"`, "Content-Length": Buffer.byteLength(body) } }, body);
  if (r.status === 200) return r.text;
  const code = /<errorCode>\s*(\d+)/.exec(r.text);
  throw Object.assign(new Error(`${action}: ${code ? "error " + code[1] : "HTTP " + r.status}`), { code: code ? Number(code[1]) : 0 });
}

/** The router, found on the local network: {type, url, localAddress}; rejects when none answers. */
function findGateway(timeoutMs = 4000) {
  return new Promise((resolve, reject) => {
    const tried = new Set(), socks = [];
    const end = (gw) => {
      clearTimeout(timer);
      for (const s of socks) try { s.close(); } catch (_) { /* closed */ }
      if (gw) resolve(gw); else reject(new Error("no UPnP router"));
    };
    const timer = setTimeout(end, timeoutMs);
    // From every network card: Windows would send it from one only, which may be a VPN's or a virtual machine's.
    for (const { address, family, internal } of Object.values(os.networkInterfaces()).flat()) {
      if (family !== "IPv4" || internal || !isPrivate(address)) continue;
      const s = dgram.createSocket("udp4");
      socks.push(s);
      s.on("error", () => {});
      s.on("message", async (m, from) => {
        const loc = /^location:\s*(\S+)/im.exec(m.toString("latin1"));
        // Any device can answer: only a description served by the device that answered, on the home network.
        try { if (!loc || tried.has(loc[1]) || new URL(loc[1]).hostname !== from.address || !isPrivate(from.address)) return; } catch (_) { return; }
        tried.add(loc[1]);
        try {
          const gw = parseGateway((await request(loc[1])).text, loc[1]);
          if (gw) end(Object.assign(gw, { localAddress: address }));
        } catch (_) { /* another device */ }
      });
      s.bind(0, address, () => {
        for (const st of ["urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:service:WANIPConnection:1"])
          s.send(`M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: "ssdp:discover"\r\nMX: 2\r\nST: ${st}\r\n\r\n`, 1900, "239.255.255.250", () => {});
      });
    }
  });
}

/** Opens (or renews) `port` towards this PC. Returns {gateway, address}: the router and its own Internet-side address. */
async function openPort(port, gateway = null) {
  const gw = gateway || await findGateway();
  const args = (lease) => ({ NewRemoteHost: "", NewExternalPort: port, NewProtocol: "TCP", NewInternalPort: port,
    NewInternalClient: gw.localAddress, NewEnabled: 1, NewPortMappingDescription: "NewLink", NewLeaseDuration: lease });
  await soap(gw, "AddPortMapping", args(LEASE_SEC)).catch((e) => {
    if (e.code !== 725) throw e;   // the router only takes openings without an end
    return soap(gw, "AddPortMapping", args(0));
  });
  const ip = /<NewExternalIPAddress>\s*([\d.]+)/.exec(await soap(gw, "GetExternalIPAddress"));
  return { gateway: gw, address: ip ? ip[1] : "" };
}

const closePort = (port, gateway) => soap(gateway, "DeletePortMapping", { NewRemoteHost: "", NewExternalPort: port, NewProtocol: "TCP" });

module.exports = { openPort, closePort, parseGateway, isPrivate, LEASE_SEC };
