import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { setTimeout as delay } from "node:timers/promises";
import net from "node:net";
import WebSocket from "ws";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const listener = net.createServer();
await new Promise((resolve) => listener.listen(0, "127.0.0.1", resolve));
const port = listener.address().port;
await new Promise((resolve) => listener.close(resolve));
const base = `http://127.0.0.1:${port}`;
const data = await mkdtemp(path.join(tmpdir(), "vix-security-"));
const binary = path.resolve(root, process.env.BUILD_DIR || "build", "vix-arena");
const child = spawn(binary, [], {
  cwd: root,
  env: { ...process.env, APP_HOST: "127.0.0.1", APP_PORT: String(port), PUBLIC_URL: base,
    ALLOWED_ORIGINS: base, ALLOW_MISSING_ORIGIN: "false", DATABASE_URL: "", DATA_DIR: data,
    BENCHMARK_SOURCE_IPS: "", MAX_CONNECTIONS_PER_IP: "1", MAX_CONNECTIONS: "3",
    HTTP_RATE_LIMIT_BURST: "1", HTTP_RATE_LIMIT_REFILL_PER_SECOND: "0.1" },
  stdio: ["ignore", "ignore", "pipe"]
});
let errors = "";
child.stderr.on("data", (chunk) => { errors = (errors + chunk).slice(-2048); });
let spawnError;
child.on("error", (error) => { spawnError = error; });
const sockets = [];
function open(ip = "198.51.100.1") {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(`${base.replace("http:", "ws:")}/ws`, { origin: base, headers: { "X-Real-IP": ip } });
    sockets.push(ws);
    ws.once("open", () => resolve(ws));
    ws.once("error", reject);
  });
}
function next(ws, type) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => { ws.off("message", receive); reject(new Error(`missing ${type}`)); }, 3000);
    function receive(raw) {
      const message = JSON.parse(raw.toString());
      if (message.type === type) { clearTimeout(timer); ws.off("message", receive); resolve(message); }
    }
    ws.on("message", receive);
  });
}
async function expectRefused(ip) {
  const ws = await open(ip);
  await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error(`connection cap was bypassed for ${ip}`)), 3000);
    ws.once("close", () => { clearTimeout(timer); resolve(); });
  });
}
try {
  let ready = false;
  for (let i = 0; i < 100; i++) {
    if (spawnError) throw spawnError;
    if (child.exitCode !== null) throw new Error(`server exited: ${errors}`);
    try { ready = (await fetch(base, { signal: AbortSignal.timeout(1000) })).ok; } catch {}
    if (ready) break;
    await delay(100);
  }
  assert(ready, "isolated server must start");
  const statuses = [];
  for (let i = 0; i < 10; i++) statuses.push((await fetch(`${base}/health`)).status);
  assert.deepEqual(statuses, [200, ...Array(9).fill(429)], "HTTP burst exhaustion must fail closed");
  const ws = await open();
  const welcome = next(ws, "welcome");
  ws.send(JSON.stringify({ type: "join", name: "a".repeat(17) + "😀" }));
  assert.equal((await welcome).type, "welcome", "Unicode boundary join must work over real WebSocket");
  for (let i = 0; i < 3; i++) await expectRefused("198.51.100.1");
  const other = await open("198.51.100.2");
  const pong = next(other, "pong");
  other.send(JSON.stringify({ type: "ping", t: 123 }));
  assert.equal((await pong).t, 123);
  const subscriber = await open("2001:db8:1:1::1");
  await expectRefused("198.51.100.3");
  other.terminate();
  await delay(200);
  // One slot is free again, so only the per-subscriber cap can refuse this.
  await expectRefused("2001:db8:1:1::2");
  subscriber.send("[".repeat(4000));
  assert.equal((await next(subscriber, "error")).message, "invalid JSON object");
  const page = await fetch(base);
  for (const [name, value] of [["cross-origin-opener-policy", "same-origin"], ["x-frame-options", "DENY"], ["x-content-type-options", "nosniff"]])
    assert.equal(page.headers.get(name), value, `${name} must be set`);
  assert.match(page.headers.get("content-security-policy"), /object-src 'none'; base-uri 'none'; form-action 'none'/);
  const revalidated = await fetch(base, { headers: { "If-None-Match": `W/${page.headers.get("etag")}` } });
  assert.equal(revalidated.status, 304, "a proxy-weakened ETag must still revalidate");
  assert.equal(child.exitCode, null, "hostile inputs must not stop server");
  console.log("security regression ok: HTTP exhaustion, Unicode, rejected teardown, global WebSocket cap, IPv6 /64 budget, headers, revalidation");
} finally {
  for (const ws of sockets) ws.terminate();
  const exited = new Promise((resolve) => child.once("close", resolve));
  child.kill("SIGTERM");
  const timer = setTimeout(() => child.kill("SIGKILL"), 5000);
  await exited;
  clearTimeout(timer);
  await rm(data, { recursive: true, force: true });
}
