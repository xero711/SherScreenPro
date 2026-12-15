// No production endpoints, persistent state, or WebRTC peers. All HTTP
// traffic from the test-only WinHTTP client stays on IPv4 loopback.
import { spawn } from "node:child_process";
import { once } from "node:events";
import { createServer } from "node:http";
import { Readable } from "node:stream";
import assert from "node:assert/strict";
import { basename, isAbsolute } from "node:path";
if (Number(process.versions.node.split(".")[0]) < 24) process.exit(77);
const exe = process.argv[2];
if (process.argv.length !== 3 || !isAbsolute(exe) || basename(exe) !== "broker_retry_test.exe") process.exit(2);
const { fixture } = await import("./memory.mjs");
const app = fixture({ local: true });
let creates = 0, releases = 0, answers = 0, polls = 0, closed = 0, offers = 0;
let firstPoll, retryMs, failed = false;
const server = createServer({ maxHeaderSize: 8192, requestTimeout: 5000, headersTimeout: 4000 }, async (req, res) => {
  try {
    const ip = req.socket.remoteAddress;
    assert.equal(ip, "127.0.0.1");
    assert.equal(req.headers.host, "127.0.0.1:" + req.socket.localPort);
    assert.match(req.url, /^\/v5\/(create|offer|answer|room|lease)$/);
    const headers = new Headers(req.headers);
    headers.set("cf-connecting-ip", ip);
    const init = { method: req.method, headers };
    if (req.method === "POST") Object.assign(init, { body: Readable.toWeb(req), duplex: "half" });
    const op = req.method + " " + req.url;
    if (op === "POST /v5/create") ++creates;
    if (op === "POST /v5/offer") ++offers;
    if (op === "DELETE /v5/room") ++closed;
    if (op === "DELETE /v5/lease" && ++releases === 2) {
      res.writeHead(404); res.end(); return;
    }
    if (op === "GET /v5/answer") {
      ++polls;
      if (polls === 1 || polls === 4) {
        if (polls === 1) firstPoll = performance.now();
        res.writeHead(429, { "Retry-After": polls === 1 ? "2" : "120" });
        res.end(); return;
      }
      if (polls === 2) retryMs = performance.now() - firstPoll;
    }
    const result = await app.handle(new Request("https://fixture.invalid" + req.url, init));
    if (op === "POST /v5/answer" && ++answers === 2) {
      assert.equal(result.status, 204);
      res.writeHead(503); res.end(); return;
    }
    res.writeHead(result.status, Object.fromEntries(result.headers));
    res.end(await result.text());
  } catch {
    failed = true;
    if (!res.headersSent) res.writeHead(503);
    res.end();
  }
});
server.maxConnections = 8;
server.listen(0, "127.0.0.1");
await once(server, "listening");
const child = spawn(exe, ["--loopback"], { windowsHide: true, stdio: ["ignore","inherit","inherit"],
  env: { ...process.env, SHER_LOOPBACK_BROKER_PORT: String(server.address().port) } });
const timeout = setTimeout(() => child.kill(), 24000);
try {
  const [code] = await once(child, "exit");
  assert.equal(code, 0);
  assert.equal(failed, false);
  assert.deepEqual([creates, releases, answers, polls, closed, offers], [4, 3, 2, 4, 4, 5]);
  assert.ok(retryMs >= 1950, "Retry-After was not respected");
  console.log("PASS: cancellation, legacy fallback, uncertain response, delayed read and bounded stop.");
} finally {
  clearTimeout(timeout);
  server.close();
  server.closeAllConnections();
  app.storage.close();
}
