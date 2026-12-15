// Offline through the actual v5 handler and SQLite store. No credentials,
// public hosts or disk-backed storage. Child accepts 127.0.0.1 only.
import { spawn } from "node:child_process";
import { once } from "node:events";
import { createServer } from "node:http";
import { Readable } from "node:stream";
import assert from "node:assert/strict";
import { basename, isAbsolute } from "node:path";
if (Number(process.versions.node.split(".")[0]) < 24) process.exit(77);
const exe = process.argv[2];
if (process.argv.length !== 3 || !isAbsolute(exe) || basename(exe) !== "broker_pairing_test.exe") process.exit(2);
const { fixture } = await import("./memory.mjs");
const app = fixture({ local: true });
let creates = 0, answers = 0, closed = 0, offers = 0, consumed = 0, failed = false;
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
    const result = await app.handle(new Request("https://fixture.invalid" + req.url, init));
    const op = req.method + " " + req.url;
    if (op === "POST /v5/create" && result.status === 201) ++creates;
    if (op === "POST /v5/offer" && result.status === 200) ++offers;
    if (op === "POST /v5/offer" && result.status === 404) ++consumed;
    if (op === "POST /v5/answer" && result.status === 204) ++answers;
    if (op === "DELETE /v5/room" && result.status === 204) ++closed;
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
const timeout = setTimeout(() => child.kill(), 50000);
try {
  const [code] = await once(child, "exit");
  assert.equal(code, 0);
  assert.equal(failed, false);
  assert.deepEqual([creates, offers, answers, closed, consumed], [3, 2, 2, 3, 2]);
  console.log("PASS: v5 one-use code, two authenticated handshakes, consumed replay rejection and cancellation.");
} finally {
  clearTimeout(timeout);
  server.close();
  server.closeAllConnections();
  app.storage.close();
}
