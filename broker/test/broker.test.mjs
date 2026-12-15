import { test } from "node:test";
import assert from "node:assert/strict";
import { fixture } from "./memory.mjs";
import { options, sdp } from "./sample.mjs";
import { canonicalToken, privateKeys, token } from "../src/privacy.mjs";
import { network } from "../src/http.mjs";
import { description } from "../src/sdp.mjs";
import { TTL, LEASE, COOLDOWN } from "../src/store.mjs";

function harness(t, config = {}) {
  let ms = 1700000000000;
  const app = fixture({ now: () => ms, ...config });
  t.after(() => app.storage.close());
  const raw = (path, ...args) => app.handle(new Request("https://fixture.invalid/v5/" + path, options(...args)));
  const call = async (path, status, ...args) => {
    const r = await raw(path, ...args);
    assert.equal(r.status, status);
    assert.ok(r.headers.get("cache-control").includes("no-store"));
    assert.equal(r.headers.get("access-control-allow-origin"), null);
    const value = await r.text();
    if (status === 204 || status >= 400) assert.ok(!value);
    return value;
  };
  const create = async () => {
    const data = await call("create", 201, "POST", sdp(true));
    const [code, host] = data.split(" ");
    assert.ok(data.length === 48 && /^[0-9]{4}$/.test(code) && canonicalToken(host));
    return { code, host };
  };
  const reserve = async code => {
    const data = await call("offer", 200, "POST", code);
    const guest = data.slice(0, 43);
    assert.ok(canonicalToken(guest) && data.slice(43) === "\n" + sdp(true));
    return guest;
  };
  return {
    ...app, raw, call, create, reserve, advance: delta => { ms += delta; },
    tick: () => app.storage.trigger(() => app.engine.alarm()),
    rows: sql => app.storage.sql.exec(sql).toArray(),
  };
}

test("single room lifecycle, wrong roles, idempotent read and immediate revocation", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  await h.call("answer", 204, "GET", null, host);
  const guest = await h.reserve(code);
  assert.ok(guest !== host);
  await h.call("offer", 404, "POST", code);
  await h.call("answer", 404, "GET", null, guest);
  await h.call("room", 404, "DELETE", null, guest);
  await h.call("answer", 404, "POST", sdp(false), host);
  await h.call("answer", 400, "POST", sdp(true), guest);
  await h.call("answer", 204, "POST", sdp(false), guest);
  await h.call("answer", 404, "POST", sdp(false), guest);
  await h.call("offer", 404, "POST", code);
  for (let i = 0; i < 2; i++) assert.ok(await h.call("answer", 200, "GET", null, host) === sdp(false));
  await h.call("room", 204, "DELETE", null, host);
  await h.call("answer", 404, "GET", null, host);
  await h.call("room", 404, "DELETE", null, host);
  await h.call("offer", 404, "POST", code);
  const [row] = h.rows("SELECT * FROM rooms");
  assert.ok(!row.offer && !row.answer && !row.host && !row.guest);
});

test("parallel guests and submissions have exactly one winner each", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  const attempts = await Promise.all(Array.from({ length: 5 }, () => h.raw("offer","POST",code)));
  assert.deepEqual(attempts.map(x => x.status).sort(), [200,404,404,404,404]);
  const guest = (await attempts.find(x => x.status === 200).text()).slice(0,43);
  const submits = await Promise.all(Array.from({ length: 6 }, () => h.raw("answer","POST", sdp(false), guest)));
  assert.deepEqual(submits.map(x => x.status).sort(), [204,404,404,404,404,404]);
  assert.ok(await h.call("answer", 200, "GET", null, host) === sdp(false));
});

test("only the pending guest can release without extending expiry or reviving a consumed code", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  const deadline = h.rows("SELECT expires,forget_at FROM rooms");
  const guest = await h.reserve(code);
  await h.call("lease", 404, "DELETE", null, host);
  await h.call("lease", 404, "DELETE", null, token());
  await h.call("offer", 404, "POST", code);
  h.advance(LEASE - 1);
  await h.call("lease", 204, "DELETE", null, guest);
  const next = await h.reserve(code);
  assert.notEqual(guest, next);
  await h.call("lease", 404, "DELETE", null, guest);
  await h.call("answer", 404, "POST", sdp(false), guest);
  await h.call("answer", 204, "POST", sdp(false), next);
  await h.call("lease", 404, "DELETE", null, next);
  await h.call("offer", 404, "POST", code);
  assert.deepEqual(h.rows("SELECT expires,forget_at FROM rooms"), deadline);
  assert.equal(await h.call("answer", 200, "GET", null, host), sdp(false));
});

test("late lease cleanup cannot cancel a new reservation or an expired room", async t => {
  const h = harness(t);
  const { code } = await h.create();
  const first = await h.reserve(code);
  h.advance(LEASE);
  await h.call("lease", 404, "DELETE", null, first);
  const second = await h.reserve(code);
  await h.call("lease", 404, "DELETE", null, first);
  await h.call("lease", 204, "DELETE", null, second);
  h.advance(TTL - LEASE - 1);
  const third = await h.reserve(code);
  h.advance(1);
  await h.call("lease", 404, "DELETE", null, third);
  await h.call("offer", 404, "POST", code);
});

test("cancellation while an answer is sealing cannot resurrect the old guest", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  const guest = await h.reserve(code);
  const keys = await h.getKeys();
  const seal = keys.seal;
  let next;
  keys.seal = async (...args) => {
    keys.seal = seal;
    const result = await seal(...args);
    await h.call("lease", 204, "DELETE", null, guest);
    next = await h.reserve(code);
    return result;
  };
  await h.call("answer", 404, "POST", sdp(false), guest);
  await h.call("answer", 204, "GET", null, host);
  await h.call("answer", 204, "POST", sdp(false), next);
  assert.equal(await h.call("answer", 200, "GET", null, host), sdp(false));
});

test("concurrent cancellation and answer have exactly one winner", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  const guest = await h.reserve(code);
  const [released, answered] = await Promise.all([
    h.raw("lease", "DELETE", null, guest),
    h.raw("answer", "POST", sdp(false), guest)
  ]);
  assert.deepEqual([released.status, answered.status].sort(), [204,404]);
  if (answered.status === 204) {
    await h.call("offer", 404, "POST", code);
    assert.equal(await h.call("answer", 200, "GET", null, host), sdp(false));
  } else {
    await h.call("answer", 204, "GET", null, host);
    assert.notEqual(await h.reserve(code), guest);
  }
});

test("release budget is separate and does not reset the original attempt budget", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  for (let i = 0; i < 5; ++i) {
    const guest = await h.reserve(code);
    await h.call("lease", 204, "DELETE", null, guest);
  }
  await h.call("lease", 429, "DELETE", null, token());
  await h.call("offer", 429, "POST", code);
  await h.call("room", 204, "DELETE", null, host);
});

test("poll rate limit does not close a pending room and resets on the original rolling clock", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  for (let i = 0; i < 60; ++i) await h.call("answer", 204, "GET", null, host);
  await h.call("answer", 429, "GET", null, host);
  await h.call("answer", 204, "POST", sdp(false), await h.reserve(code));
  h.advance(9999);
  await h.call("answer", 429, "GET", null, host);
  h.advance(1);
  assert.equal(await h.call("answer", 200, "GET", null, host), sdp(false));
});

test("guest lease expires; absolute room expiry enforced before cleanup", async t => {
  const h = harness(t);
  const { code, host } = await h.create();
  const first = await h.reserve(code);
  h.advance(LEASE - 1);
  await h.call("offer", 404, "POST", code);
  h.advance(1);
  const second = await h.reserve(code);
  assert.ok(second !== first);
  await h.call("answer", 404, "POST", sdp(false), first);
  await h.call("answer", 204, "POST", sdp(false), second);
  h.advance(TTL - LEASE - 1);
  await h.call("answer", 200, "GET", null, host);
  h.advance(1);
  await h.call("answer", 404, "GET", null, host);
  await h.call("offer", 404, "POST", code);
  await h.tick();
  const [row] = h.rows("SELECT * FROM rooms");
  assert.ok(!row.offer && !row.answer && !row.host && !row.guest);
  assert.ok(await h.storage.getAlarm() !== null);
  h.advance(COOLDOWN);
  await h.tick();
  assert.equal(h.rows("SELECT * FROM rooms").length, 0);
  assert.equal(h.rows("SELECT * FROM quota").length, 0);
  assert.equal(await h.storage.getAlarm(), null);
});

test("lease replaced during offer decrypt cannot release stale SDP", async t => {
  const h = harness(t);
  const { code } = await h.create();
  const keys = await h.getKeys();
  const open = keys.open;
  let replacement;
  keys.open = async (...args) => {
    keys.open = open;
    const result = await open(...args);
    h.advance(LEASE);
    replacement = await h.reserve(code);
    return result;
  };
  await h.call("offer", 404, "POST", code);
  assert.ok(canonicalToken(replacement));
  await h.call("answer", 204, "POST", sdp(false), replacement);
});

for (const phase of ["offer", "answer"]) {
  test("cancel during " + phase + " decrypt returns no plaintext", async t => {
    const h = harness(t);
    const { code, host } = await h.create();
    if (phase === "answer") await h.call("answer", 204, "POST", sdp(false), await h.reserve(code));
    const keys = await h.getKeys();
    const open = keys.open;
    let cancelled = false;
    keys.open = async (...args) => {
      const result = await open(...args);
      await h.call("room", 204, "DELETE", null, host);
      cancelled = true;
      return result;
    };
    if (phase === "offer") await h.call("offer", 404, "POST", code);
    else await h.call("answer", 404, "GET", null, host);
    assert.ok(cancelled);
  });
}

test("collision detection honors deletion cooldown", async t => {
  const h = harness(t);
  const { host, code } = await h.create();
  const id = await (await h.getKeys()).tag("code", code);
  const collision = () => h.engine.store.create([id], token(), new ArrayBuffer(20), h.engine.now());
  assert.equal(collision(), -1);
  await h.call("room", 204, "DELETE", null, host);
  h.advance(TTL + COOLDOWN - 1);
  assert.equal(collision(), -1);
  h.advance(1);
  assert.equal(collision(), 0);
});

test("SQLite stores no clear credentials, source IP or SDP; AES-GCM tamper fails closed", async t => {
  const h = harness(t);
  const { host, code } = await h.create();
  const [room] = h.rows("SELECT * FROM rooms");
  assert.ok(room.code !== code && room.host !== host);
  assert.ok(room.offer.length === sdp(true).length + 28);
  assert.ok(!Buffer.from(room.offer).includes("a=ice-ufrag"));
  assert.ok(h.rows("SELECT scope FROM quota").every(r => !r.scope.includes("198.51.100.10")));
  const broken = new Uint8Array(room.offer);
  broken[0] ^= 1;
  h.storage.sql.exec("UPDATE rooms SET offer=?", broken);
  await h.call("offer", 503, "POST", code);
});

test("missing, short, padded, degenerate or noncanonical keys fail closed", async t => {
  const malformed = token().slice(0, 42) + "B";
  for (const secret of [undefined, "a", "A".repeat(43), token() + "=", malformed])
    await assert.rejects(() => privateKeys(secret));
  const h = harness(t, { key: "" });
  await h.call("create", 503, "POST", sdp(true));
  assert.equal(h.rows("SELECT * FROM rooms").length, 0);
});

test("HTTP rejects browser, forwarding, path, method, framing and bearer ambiguities", async t => {
  const h = harness(t);
  for (const name of ["origin","sec-fetch-site","sec-fetch-mode","sec-fetch-dest","cookie","cf-worker",
    "transfer-encoding","upgrade","proxy-authorization","content-encoding","x-http-method-override"]) {
    await h.call("create", 404, "POST", sdp(true), "", "192.0.2.1", { [name]: "x" });
  }
  await h.call("offer", 403, "POST", "1234", "", "", { "x-forwarded-for": "192.0.2.22" });
  await h.call("offer", 403, "POST", "1234", "", "1.2.3.4, 1.2.3.5");
  await h.call("offer?hint=x", 404, "POST", "1234");
  await h.call("offer", 404, "GET");
  await h.call("room", 404, "POST", "1234");
  await h.call("answer", 404, "GET", null, token() + "=");
  await h.call("answer", 404, "GET", null, token().slice(0, 42) + "Z");
  await h.call("create", 404, "POST", sdp(true), token());
  await h.call("offer", 415, "POST", "1234", "", "192.0.2.1", { "content-type": "application/json" });
  await h.call("offer", 413, "POST", "12345");
  await h.call("offer", 400, "POST", "123X");
  await h.call("offer", 400, "POST", "12あ", "", "192.0.2.1", { "content-length": "4" });
  await h.call("create", 400, "POST", sdp(true), "", "192.0.2.1", { "content-length": "1024" });
  await h.call("create", 413, "POST", "a".repeat(2049));
  const insecure = await h.handle(new Request("http://fixture.invalid/v5/offer", options("POST", "1234")));
  assert.equal(insecure.status, 404);
  assert.equal(h.rows("SELECT * FROM rooms").length, 0);
});

test("canonical network identity and exact sliding limits for shared IPv6 /64", async t => {
  const h = harness(t);
  assert.equal(network("::ffff:192.0.2.3"), network("192.0.2.3"));
  assert.equal(network("::FFFF:C000:0203"), network("192.0.2.3"));
  assert.equal(network("2001:db8:1::a"), network("2001:0db8:0001:0:0:0:1:b"));
  for (const bad of ["",":",":::", "1::2::3","01.2.3.4","2001:db8::1%2","::ffff:0.1.2.999"])
    assert.equal(network(bad), null);
  for (let i = 0; i < 5; ++i) await h.call("offer", 404, "POST", "0000", "", "2001:db8:1::" + i);
  h.advance(TTL - 1);
  await h.call("offer", 429, "POST", "1234", "", "2001:db8:1::f", { "x-forwarded-for": "1.1.1.1" });
  await h.call("offer", 404, "POST", "0000", "", "2001:db8:2::f");
  h.advance(1);
  await h.call("offer", 404, "POST", "1234", "", "2001:db8:1::9");
});

test("aggregate limit saturates before allocating additional network rows", async t => {
  const h = harness(t);
  for (let i = 1; i <= 20; ++i) await h.call("offer", 404, "POST", "0000", "", "192.0.2." + i);
  for (let i = 21; i <= 30; ++i) await h.call("offer", 429, "POST", "1111", "", "192.0.2." + i);
  assert.equal(h.rows("SELECT * FROM quota").length, 21);
  h.advance(TTL);
  await h.tick();
  assert.equal(h.rows("SELECT * FROM quota").length, 0);
});

test("strict native SDP profile rejects non-public routes and field substitutions", () => {
  const offer = sdp(true);
  assert.ok(description(offer, true) && description(sdp(false), false));
  assert.ok(!description(offer, false));
  for (const ip of ["0.0.0.0","127.0.0.1","192.168.1.1","100.64.1.1","169.254.1.1","172.16.1.1",
    "172.31.255.255","10.0.0.1","198.19.1.1","192.0.2.1","198.51.100.1","203.0.113.1",
    "224.0.0.1","255.255.255.255","127.1","8.8.8.08","375.1.1.1","::1","name.invalid"]) {
    assert.ok(!description(sdp(true, ip), true));
  }
  for (const invalid of [sdp(true,"8.8.8.8","1023"),sdp(true,"8.8.8.8","65536"),
    offer.replace("UDP 1694498815","TCP 1694498815"), offer.replace("srflx","relay"),
    offer.replace("0.0.0.0","127.0.0.1"), offer.replace("actpass","passive"),
    offer.replace("8.8.8.8","1.1.1.1"),offer.replace("sha-256","sha-1"),offer.replace("49123","49124"),
    offer.replace("a=ice-options:ice2","a=ice-options:ice2 trickle"),offer.replace("a=mid:0","a=mid:1"),
    offer.replaceAll("\r\n","\n"),offer + "a=malformed\r\n", offer + "\0"]) {
    assert.ok(!description(invalid, true));
  }
});
