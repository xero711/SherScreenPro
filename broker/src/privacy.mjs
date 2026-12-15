// BROKER_KEY is server-only. Purpose-separated keys are not client authentication.
const ascii = new TextEncoder();
const text = new TextDecoder("utf-8", { fatal: true });
export const canonicalToken = s => typeof s === "string" && s.length === 43 &&
  /^[A-Za-z0-9_-]{42}[AEIMQUYcgkosw048]$/.test(s);

function pack(bytes) {
  return btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

export function token() {
  return pack(crypto.getRandomValues(new Uint8Array(32)));
}

export function roomCode() {
  // Rejection sampling: exactly 6 equally likely draws per four-digit code.
  const sample = new Uint16Array(1);
  for (let i = 0; i < 16; ++i) {
    crypto.getRandomValues(sample);
    if (sample[0] < 60000) return String(sample[0] % 10000).padStart(4, "0");
  }
  throw new Error("rng");
}

export async function privateKeys(secret) {
  if (!canonicalToken(secret)) throw new Error("broker disabled");
  const raw = Uint8Array.from(atob(secret.replace(/-/g, "+").replace(/_/g, "/") + "="), c => c.charCodeAt(0));
  if (raw.every(b => b === raw[0])) throw new Error("broker disabled");
  const master = await crypto.subtle.importKey("raw", raw, "HKDF", false, ["deriveKey"]);
  raw.fill(0);
  const derive = (info, algorithm, uses) => crypto.subtle.deriveKey({
    name: "HKDF", hash: "SHA-256", info: ascii.encode(info), salt: ascii.encode("SherScreenPro/broker/v5"),
  }, master, algorithm, false, uses);
  const [index, data] = await Promise.all([
    derive("index", { name: "HMAC", hash: "SHA-256", length: 256 }, ["sign"]),
    derive("storage", { name: "AES-GCM", length: 256 }, ["encrypt", "decrypt"]),
  ]);
  return {
    async tag(scope, value) {
      const signed = await crypto.subtle.sign("HMAC", index, ascii.encode(scope + ":" + value));
      return pack(new Uint8Array(signed));
    },
    async seal(label, plain) {
      const iv = crypto.getRandomValues(new Uint8Array(12));
      const ciphertext = await crypto.subtle.encrypt({
        name: "AES-GCM", iv, additionalData: ascii.encode(label),
      }, data, ascii.encode(plain));
      const sealed = new Uint8Array(12 + ciphertext.byteLength);
      sealed.set(iv);
      sealed.set(new Uint8Array(ciphertext), 12);
      return sealed.buffer;
    },
    async open(label, stored) {
      const bytes = new Uint8Array(stored);
      const clear = await crypto.subtle.decrypt({
        name: "AES-GCM", iv: bytes.subarray(0, 12), additionalData: ascii.encode(label),
      }, data, bytes.subarray(12));
      return text.decode(clear);
    },
  };
}
