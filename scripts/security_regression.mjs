import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { next, startServer } from "./lib/test_server.mjs";

const server = await startServer({
  MAX_CONNECTIONS_PER_IP: "1", MAX_CONNECTIONS: "3", HTTP_RATE_LIMIT_BURST: "1", HTTP_RATE_LIMIT_REFILL_PER_SECOND: "0.1"
});
const { base, open } = server;
async function expectRefused(ip) {
  const ws = await open(ip);
  await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error(`connection cap was bypassed for ${ip}`)), 3000);
    ws.once("close", () => { clearTimeout(timer); resolve(); });
  });
}
try {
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
  assert.equal((await fetch(base)).status, 200, "hostile inputs must not stop the server");
  console.log("security regression ok: HTTP exhaustion, Unicode, rejected teardown, global WebSocket cap, IPv6 /64 budget, headers, revalidation");
} finally {
  await server.stop();
}
