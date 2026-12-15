// Wire profile mirrors src/signaling/wan_sdp.h. No SDP rewriting, DNS or network I/O.
export const MAX_SDP = 2048;

function number(text, min, max) {
  return /^(0|[1-9][0-9]{0,9})$/.test(text) && +text >= min && +text <= max;
}

export function ipv4(text) {
  const parts = text.split(".");
  return parts.length === 4 && parts.every(s => number(s, 0, 255));
}

const special = new Set([
  "192.0.0", "192.0.2", "192.31.196", "192.52.193", "192.88.99",
  "192.175.48", "198.51.100", "203.0.113",
]);

export function publicRoute(ip) {
  if (!ipv4(ip)) return false;
  const [a, b, c] = ip.split(".").map(Number);
  return a > 0 && a < 224 && a !== 10 && a !== 127 &&
    !(a === 100 && b >= 64 && b <= 127) && !(a === 169 && b === 254) &&
    !(a === 172 && b >= 16 && b <= 31) && !(a === 192 && b === 168) &&
    !(a === 198 && (b === 18 || b === 19)) && !special.has([a, b, c].join("."));
}

export function description(text, offer, allowed = publicRoute) {
  if (typeof text !== "string" || !text.length || text.length > MAX_SDP ||
      !text.endsWith("\r\n")) return false;
  const l = text.slice(0, -2).split("\r\n");
  if (l.length < 19 || l.length > 22 ||
      l.some(s => !/^[\x20-\x7e]{3,512}$/.test(s))) return false;
  const origin = /^o=rtc ([0-9]+) 0 IN IP4 ([0-9.]+)$/.exec(l[1]);
  const media = /^m=application ([0-9]+) UDP\/DTLS\/SCTP webrtc-datachannel$/.exec(l[8]);
  if (!origin || !number(origin[1], 0, 0xffffffff) || !media ||
      l[0] !== "v=0" || l[2] !== "s=-" || l[3] !== "t=0 0" ||
      l[4] !== "a=group:BUNDLE 0" || l[5] !== "a=msid-semantic:WMS *" ||
      l[6] !== "a=ice-options:ice2" ||
      !/^a=fingerprint:sha-256 (?:[A-Fa-f0-9]{2}:){31}[A-Fa-f0-9]{2}$/.test(l[7]) ||
      l[9] !== "c=IN IP4 " + origin[2] || l[10] !== "a=mid:0" || l[11] !== "a=sendrecv" ||
      l[12] !== "a=sctp-port:5000" || l[13] !== "a=max-message-size:32768" ||
      l[14] !== "a=setup:" + (offer ? "actpass" : "active") ||
      !/^a=ice-ufrag:[a-zA-Z0-9+/]{4}$/.test(l[15]) ||
      !/^a=ice-pwd:[a-zA-Z0-9+/]{22}$/.test(l[16]) ||
      l.at(-1) !== "a=end-of-candidates") return false;
  const foundations = new Set(), endpoints = new Set();
  for (let i = 17; i < l.length - 1; ++i) {
    const m = /^a=candidate:([0-9]+) 1 UDP ([0-9]+) ([0-9.]+) ([0-9]+) typ (?:host|srflx raddr 0\.0\.0\.0 rport 0)$/.exec(l[i]);
    if (!m || !number(m[1], 1, 0xffffffff) || !number(m[2], 1, 0x7fffffff) ||
        !number(m[4], 1024, 65535) || !allowed(m[3])) return false;
    if (i === 17 && (m[3] !== origin[2] || m[4] !== media[1])) return false;
    const route = m[3] + ":" + m[4];
    if (foundations.has(m[1]) || endpoints.has(route)) return false;
    foundations.add(m[1]); endpoints.add(route);
  }
  return true;
}
