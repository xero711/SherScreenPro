// Native test bridge: IPv4 loopback only, no internet, no production SDP,
 // no disk, no deploys. Requires a parent keeping stdin open.
import { createServer } from "node:http";
import { Readable } from "node:stream";
import { fixture } from "./memory.mjs";

const args = process.argv.slice(2);
if (args.length && (args.length !== 2 || args[0] !== "--port" ||
    !/^[0-9]{1,5}$/.test(args[1]) || +args[1] > 65535)) process.exit(2);
const port = Number(args[1] ?? 0);
const app = fixture({ local: true });
const server = createServer({ maxHeaderSize: 8192, requestTimeout: 6000, headersTimeout: 4000 }, async (req, res) => {
  try {
    const ip = req.socket.remoteAddress;
    if (ip !== "127.0.0.1" || req.headers.host !== "127.0.0.1:" + req.socket.localPort ||
        !/^\/v5\/(create|offer|answer|room|lease)$/.test(req.url)) {
      res.writeHead(404); res.end(); return;
    }
    const headers = new Headers(req.headers);
    headers.set("cf-connecting-ip", ip);
    const init = { method: req.method, headers };
    if (req.method === "POST") Object.assign(init, { body: Readable.toWeb(req), duplex: "half" });
    const result = await app.handle(new Request("https://fixture.invalid" + req.url, init));
    res.writeHead(result.status, Object.fromEntries(result.headers));
    res.end(await result.text());
  } catch {
    if (!res.headersSent) res.writeHead(503);
    res.end();
  }
});
server.on("error", () => process.exit(2));
server.maxConnections = 12;
server.listen(port, "127.0.0.1", () => process.stdout.write("PORT " + server.address().port + "\n"));
let closing = false;
function stop() {
  if (closing) return;
  closing = true;
  process.stdin.pause();
  server.close(() => { app.storage.close(); process.exit(0); });
  server.closeAllConnections();
}
process.stdin.on("end", stop);
process.stdin.on("error", stop);
process.stdin.resume();
process.on("SIGINT", stop);
process.on("SIGTERM", stop);
setTimeout(stop, 15 * 60 * 1000).unref();
