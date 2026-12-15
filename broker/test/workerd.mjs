// Optional local workerd / Miniflare 5 check. Provide an existing node_modules
// directory as argv[2]. No remote calls, no credentials or deploy.
import { createRequire } from "node:module";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { token, canonicalToken } from "../src/privacy.mjs";
import { options, sdp } from "./sample.mjs";

const require = createRequire(import.meta.url);
const { Miniflare, convertV4MiniflareOptions, Log, LogLevel } = require(resolve(process.argv[2] ?? "node_modules", "miniflare"));
const root = fileURLToPath(new URL("../src", import.meta.url));
let phase = "setup";
let mf;
const expect = (v) => { if (!v) throw new Error("contract"); };
try {
  const config = convertV4MiniflareOptions({
    compatibilityDate: "2025-11-01", host: "127.0.0.1", port: 0, cf: { country: "XX" },
    log: new Log(LogLevel.NONE), modulesRoot: root,
    // Undici adds Sec-Fetch-Mode even to native test calls. Strip this one
    // test-transport artifact before invoking the unchanged Worker module.
    modules: [{
      type: "ESModule", path: resolve(root, "native-fixture.mjs"),
      contents: 'import api, {Rendezvous} from "./worker.mjs"; export {Rendezvous};' +
        'export default {fetch(req, env){const native = new Request(req);' +
        'native.headers.delete("sec-fetch-mode");return api.fetch(native, env);}};',
    }, ...["worker", "http", "engine", "store", "sdp", "privacy"].map(name => ({
      type: "ESModule", path: resolve(root, name + ".mjs"),
    }))],
    bindings: { BROKER_KEY: token() },
    durableObjects: { ROOMS: { className: "Rendezvous", useSQLite: true } },
    durableObjectsPersist: false,
    outboundService: () => new Response(null, { status: 403 }),
  });
  mf = new Miniflare(config);
  phase = "start";
  await mf.ready;
  async function call(path, expected, ...args) {
    phase = path + ":" + expected;
    const r = await mf.dispatchFetch("https://fixture.invalid/v5/" + path, options(...args));
    phase += ":" + r.status;
    expect(r.status === expected);
    expect(!r.headers.has("access-control-allow-origin"));
    return await r.text();
  }
  const [code, host] = (await call("create", 201, "POST", sdp(true))).split(" ");
  expect(/^[0-9]{4}$/.test(code) && canonicalToken(host));
  await call("answer", 204, "GET", null, host);
  const reserved = await call("offer", 200, "POST", code);
  const guest = reserved.slice(0, 43);
  expect(canonicalToken(guest) && reserved.slice(43) === "\n" + sdp(true));
  await call("offer", 404, "POST", code);
  await call("answer", 404, "POST", sdp(false), host);
  await call("answer", 204, "POST", sdp(false), guest);
  await call("answer", 404, "POST", sdp(false), guest);
  expect(await call("answer", 200, "GET", null, host) === sdp(false));
  await call("room", 204, "DELETE", null, host);
  await call("answer", 404, "GET", null, host);
  await call("create", 404, "POST", sdp(true), "", "192.0.2.5", { origin: "https://example.invalid" });
  console.log("workerd: SQLite DO, role checks, reservation, delete and origin checks passed.");
} catch (e) {
  console.error("workerd test failed:", phase, e.name, e.code ?? "");
  process.exitCode = 1;
} finally {
  await mf?.dispose().catch(() => {});
}
