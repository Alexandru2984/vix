// Checks weekend events against real servers through the public protocol.
import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { movePlayer } from "../public/js/world.js";
import { LiveClient } from "./lib/live_client.mjs";
import { startServer } from "./lib/test_server.mjs";

const servers = [];
async function serve(overrides) {
  const server = await startServer({ ROUND_SECONDS: "60", ...overrides });
  servers.push(server);
  return server;
}

async function iceSlidesTheWayTheClientPredicts() {
  const server = await serve({ WEEKLY_EVENT: "ice" });
  const { event } = await (await fetch(`${server.base}/api/rooms`)).json();
  assert.deepEqual([event.id, event.active], ["ice", true]);

  // Bots, power-ups and walls get in the way, so a disturbed run is repeated.
  for (let attempt = 1; ; attempt++) {
    const client = await LiveClient.join(server, { room: `ice-${attempt}` });
    assert.equal(client.state.round.event, "ice");
    const { rules } = client.welcome;
    const direction = client.me.x < 1000 ? 1 : -1;
    const samples = [];
    client.onState = () => samples.push({ t: client.state.serverTimeMs, ...client.me });
    client.send({ type: "input", ax: direction, ay: 0 });
    await delay(900);
    client.send({ type: "input", ax: 0, ay: 0 });
    await delay(700);
    client.send({ type: "leave" });
    const moving = samples.filter((sample) => sample.vx);
    // Walls end a slide at once; after an undisturbed one the player still moves.
    const disturbed = !samples.at(-1).vx || samples.some((sample) => sample.boostMs || sample.slowMs) || Math.max(...moving.map((sample) => Math.abs(sample.vx))) < 150 ||
      moving.some((sample, i) => i && Math.abs(sample.y - moving[i - 1].y) > 0.2);
    if (disturbed) { assert(attempt < 12, "no undisturbed slide"); continue; }

    const released = moving.findIndex((sample, i) => i && Math.abs(sample.vx) < Math.abs(moving[i - 1].vx));
    assert(moving.length - released >= 8, "the player keeps sliding after the stick is released");
    const start = moving[released];
    const last = moving.at(-1);
    const ghost = { x: start.x, y: start.y, vx: start.vx, vy: 0 };
    const steps = Math.round((last.t - start.t) / 50);
    for (let i = 0; i < steps * 3; i++) movePlayer(ghost, { x: 0, y: 0 }, 0.05 / 3, client.map, { speed: rules.speed, radius: rules.playerRadius, phasing: false, grip: rules.iceGrip });
    assert(Math.abs(ghost.x - last.x) < 8, `predicted ${ghost.x.toFixed(1)}, server ${last.x}`);
    return;
  }
}

async function goldRains() {
  const server = await serve({ WEEKLY_EVENT: "gold" });
  const client = await LiveClient.join(server, { room: "gold-rush" });
  await client.until(() => client.state.orbs.filter((orb) => orb.golden).length >= 3, "several golden stars", 25_000);
  assert(client.state.orbs.filter((orb) => orb.golden).length <= 8);
  assert.equal(client.state.orbs.find((orb) => orb.golden).value, 20);
  assert(!client.sawEvent("golden", "golden_taken"), "single stars are not announced during a gold rush");
}

async function turboRecharges() {
  const server = await serve({ WEEKLY_EVENT: "turbo" });
  const client = await LiveClient.join(server, { room: "turbo" });
  client.send({ type: "ability", ability: "dash" });
  await client.until(() => client.me.abilities.dashCooldownMs, "dash cooldown");
  assert(client.me.abilities.dashCooldownMs <= client.welcome.rules.turboDashCooldownMs);
  await delay(1400);
  client.send({ type: "ability", ability: "dash" });
  await client.until(() => client.log.filter((message) => message.type === "ability" && message.id === client.id).length === 2, "second dash");
}

async function eventsCanBeSwitchedOff() {
  const server = await serve({ WEEKLY_EVENT: "off" });
  assert(!("event" in await (await fetch(`${server.base}/api/rooms`)).json()));
  const client = await LiveClient.join(server, {});
  assert(!("event" in client.state.round));
  await assert.rejects(startServer({ WEEKLY_EVENT: "lava" }), "an unknown event is a configuration error");
}

try {
  await Promise.all([iceSlidesTheWayTheClientPredicts(), goldRains(), turboRecharges(), eventsCanBeSwitchedOff()]);
  console.log("features regression ok: weekend events");
} finally {
  await Promise.all(servers.map((server) => server.stop()));
}
