import { canonicalToken } from "./privacy.mjs";
import { ipv4, MAX_SDP } from "./sdp.mjs";

const api = new Map([
  ["POST /v5/create", "create"], ["POST /v5/offer", "offer"],
  ["POST /v5/answer", "submit"], ["GET /v5/answer", "poll"], ["DELETE /v5/room", "delete"],
  ["DELETE /v5/lease", "release"],
]);
const responseHeaders = {
  "Content-Type": "text/plain; charset=us-ascii",
  "Cache-Control": "private, no-store, max-age=0",
  "Pragma": "no-cache",
  "Content-Security-Policy": "default-src 'none'",
  "X-Content-Type-Options": "nosniff",
  "Referrer-Policy": "no-referrer",
  "Cross-Origin-Resource-Policy": "same-origin",
};
export function response(status, value = null) {
  return new Response(value, { status, headers: responseHeaders });
}

// Cloudflare-provided source /32 or /64. Normalize compressed, embedded and
// mapped IPv4 before accounting, never trust X-Forwarded-For or caller IDs.
export function network(address) {
  if (!address || address.length > 45) return null;
  if (ipv4(address)) return "4:" + address;
  if (address.includes(".")) {
    const split = address.lastIndexOf(":");
    const last = address.slice(split + 1);
    if (split < 0 || !ipv4(last)) return null;
    const [a,b,c,d] = last.split(".").map(Number);
    address = address.slice(0, split + 1) + (a * 256 + b).toString(16) + ":" + (c * 256 + d).toString(16);
  }
  const pieces = address.split("::");
  if (pieces.length > 2) return null;
  const left = pieces[0] ? pieces[0].split(":") : [];
  const right = pieces[1] ? pieces[1].split(":") : [];
  const space = 8 - left.length - right.length;
  if (pieces.length === 2 ? space < 1 : space !== 0) return null;
  const words = [...left, ...Array(space).fill("0"), ...right];
  if (words.some(w => !/^[a-f0-9]{1,4}$/i.test(w))) return null;
  const n = words.map(w => parseInt(w, 16));
  if (n.slice(0, 5).every(v => v === 0) && n[5] === 0xffff) {
    return "4:" + [n[6] >> 8, n[6] & 255, n[7] >> 8, n[7] & 255].join(".");
  }
  return "6:" + n.slice(0, 4).map(v => v.toString(16)).join(":");
}

async function asciiBody(stream, length) {
  if (!stream) return null;
  const reader = stream.getReader();
  const bytes = new Uint8Array(length);
  let cursor = 0, timer;
  const deadline = new Promise(resolve => { timer = setTimeout(() => resolve(null), 4000); });
  try {
    for (let i = 0; i <= length; ++i) {
      const part = await Promise.race([reader.read(), deadline]);
      if (!part) return null;
      if (part.done) return cursor === length ? String.fromCharCode(...bytes) : null;
      if (!part.value.length || part.value.length > length - cursor || part.value.some(v => v > 127)) return null;
      bytes.set(part.value, cursor);
      cursor += part.value.length;
    }
    return null;
  } finally {
    clearTimeout(timer);
    reader.cancel().catch(() => {});
  }
}

export async function route(request, getKeys, invoke) {
  try {
    const url = new URL(request.url);
    const h = request.headers;
    const action = api.get(request.method + " " + url.pathname);
    if (url.protocol !== "https:" || url.port || request.url !== url.origin + url.pathname || !action ||
        ["origin", "sec-fetch-site", "sec-fetch-mode", "sec-fetch-dest", "cookie", "upgrade",
         "content-encoding", "transfer-encoding", "x-http-method-override", "proxy-authorization",
         "cf-worker"].some(name => h.has(name))) return response(404);
    const prefix = network(h.get("cf-connecting-ip"));
    if (!prefix) return response(403);
    const auth = h.get("authorization");
    const needsAuth = action !== "offer" && action !== "create";
    if (needsAuth ? !auth?.startsWith("Bearer ") || !canonicalToken(auth.slice(7)) : auth !== null)
      return response(404);
    const size = h.get("content-length");
    let body = "";
    if (request.method === "POST") {
      if (!/^text\/plain(?:\s*;\s*charset=(?:us-ascii|utf-8))?$/i.test(h.get("content-type") ?? ""))
        return response(415);
      if (!/^[1-9][0-9]{0,3}$/.test(size ?? "") || +size > MAX_SDP || (action === "offer" && +size !== 4))
        return response(413);
      body = await asciiBody(request.body, +size);
      if (!body || (action === "offer" && !/^[0-9]{4}$/.test(body))) return response(400);
    } else if ((size !== null && size !== "0") || request.body !== null) return response(400);
    const keys = await getKeys();
    const source = await keys.tag("network", prefix);
    const { status, value } = await invoke(action, source, auth?.slice(7) ?? "", body);
    return response(status, value ?? null);
  } catch {
    // Never include headers, addresses, exception strings, SQL or bodies.
    return response(503);
  }
}
