// Starts an isolated server on a free loopback port for live protocol tests.
import { spawn } from "node:child_process";
import { mkdtemp, rm } from "node:fs/promises";
import net from "node:net";
import { tmpdir } from "node:os";
import path from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import WebSocket from "ws";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");

export async function startServer(overrides = {}) {
  const listener = net.createServer();
  await new Promise((resolve) => listener.listen(0, "127.0.0.1", resolve));
  const port = listener.address().port;
  await new Promise((resolve) => listener.close(resolve));

  const base = `http://127.0.0.1:${port}`;
  const data = await mkdtemp(path.join(tmpdir(), "vix-live-"));
  const child = spawn(path.resolve(root, process.env.BUILD_DIR || "build", "vix-arena"), [], {
    cwd: root,
    env: { ...process.env, APP_HOST: "127.0.0.1", APP_PORT: String(port), PUBLIC_URL: base,
      ALLOWED_ORIGINS: base, ALLOW_MISSING_ORIGIN: "false", DATABASE_URL: "", DATA_DIR: data,
      BENCHMARK_SOURCE_IPS: "", WEEKLY_EVENT: "off", ...overrides },
    stdio: ["ignore", "ignore", "pipe"]
  });
  // An uncaught error skips stop(); the server must not outlive the test.
  process.once("exit", () => child.kill("SIGKILL"));
  let errors = "";
  let spawnError;
  child.stderr.on("data", (chunk) => { errors = (errors + chunk).slice(-16384); });
  child.on("error", (error) => { spawnError = error; });
  const sockets = [];

  const server = {
    base,
    // Loopback is a trusted proxy, so X-Real-IP selects the client address.
    open(ip = "198.51.100.1") {
      return new Promise((resolve, reject) => {
        const ws = new WebSocket(`${base.replace("http:", "ws:")}/ws`, { origin: base, headers: { "X-Real-IP": ip } });
        sockets.push(ws);
        ws.once("open", () => resolve(ws));
        ws.once("error", reject);
      });
    },
    async stop() {
      for (const ws of sockets) if (ws.readyState !== WebSocket.CLOSED) ws.terminate();
      if (child.exitCode === null && !spawnError) {
        const exited = new Promise((resolve) => child.once("exit", resolve));
        child.kill("SIGTERM");
        await Promise.race([exited, delay(5000).then(() => child.kill("SIGKILL"))]);
      }
      await rm(data, { recursive: true, force: true });
      // Crashes and sanitizer reports surface as a failed exit.
      if (child.exitCode !== 0) throw new Error(`server exited with ${child.exitCode ?? child.signalCode}: ${errors}`);
    }
  };

  for (let i = 0; i < 100; i++) {
    if (spawnError || child.exitCode !== null) break;
    try {
      if ((await fetch(base, { signal: AbortSignal.timeout(1000) })).ok) return server;
    } catch { /* not listening yet */ }
    await delay(100);
  }
  await server.stop();
  throw spawnError || new Error(`isolated server did not start: ${errors}`);
}

export function next(ws, type, timeoutMs = 3000) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => { ws.off("message", receive); reject(new Error(`missing ${type}`)); }, timeoutMs);
    function receive(raw) {
      const message = JSON.parse(raw.toString());
      if (message.type === type) { clearTimeout(timer); ws.off("message", receive); resolve(message); }
    }
    ws.on("message", receive);
  });
}
