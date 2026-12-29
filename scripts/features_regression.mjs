// Checks weekend events, the daily challenge, shared scores and reserved names
// against real servers through the public protocol. Set TEST_DATABASE_URL to a
// disposable database to keep records in PostgreSQL instead of a file.
import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { movePlayer } from "../public/js/world.js";
import { LiveClient } from "./lib/live_client.mjs";
import { next, startServer } from "./lib/test_server.mjs";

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

const alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
const newCode = () => [...crypto.getRandomValues(new Uint8Array(20))].map((byte) => alphabet[byte % 32]).join("");
// Unique per run, because a test database keeps what earlier runs reserved.
const tag = newCode().slice(0, 6);

// What the very first state shows of a court.
const courtOf = ({ first: { round, orbs, powerups, hazards, players } }) => ({
  mode: round.mode, map: round.map,
  things: [orbs, powerups, hazards].map((list) => list.map(({ x, y }) => [x, y])),
  bots: players.filter((player) => player.bot).map(({ name, style, x, y }) => [name, style, x, y]).sort(),
  start: players.filter((player) => !player.bot).map(({ x, y }) => [x, y])
});

const data = await mkdtemp(path.join(tmpdir(), "vix-features-"));
const settings = { ROUND_SECONDS: "5", INTERMISSION_SECONDS: "4", DATA_DIR: data, DATABASE_URL: process.env.TEST_DATABASE_URL || "" };
const ana = { name: `Ana ${tag}`, key: newCode(), challenge: "daily" };
const read = async (server, route) => { const response = await fetch(server.base + route); return { status: response.status, body: await response.json() }; };
const refusal = async (server, message) => {
  const ws = await server.open("198.51.100.250");
  const error = next(ws, "error");
  ws.send(JSON.stringify({ type: "join", ...message }));
  return (await error).message;
};

async function dailyChallenge(server) {
  const client = await LiveClient.join(server, ana);
  const rival = await LiveClient.join(server, { name: `Dan ${tag}`, key: newCode(), challenge: "daily" });
  assert.deepEqual(courtOf(client), courtOf(rival), "everybody starts on the same court");
  assert.notEqual(client.welcome.room, rival.welcome.room);
  assert.equal(client.first.round.run.official, true);
  client.chaseOrbs();
  client.send({ type: "ability", ability: "dash" });
  await client.until(() => client.state.results?.run, "daily result", 12_000);
  const { run, standings } = client.state.results;
  const { score } = standings.find((row) => row.id === client.id);
  assert(run.official && run.rank >= 1 && run.rank <= run.players && /^[a-z0-9]{10}$/.test(run.id));
  const { body: daily } = await read(server, `/api/daily?score=${run.id}`);
  assert.deepEqual([daily.you.name, daily.you.score, daily.you.rank], [ana.name, score, run.rank]);
  assert(daily.secondsRemaining > 0 && daily.secondsRemaining <= 86_400);
  assert(!JSON.stringify(daily).includes(ana.key));

  const shared = next(client.ws, "shared");
  client.send({ type: "share" });
  assert.equal((await shared).id, run.id);
  const { body: challenge } = await read(server, `/api/challenge?id=${run.id}`);
  assert.deepEqual([challenge.name, challenge.score, challenge.today], [ana.name, score, true]);
  const friend = await LiveClient.join(server, { name: "Friend", challenge: run.id });
  assert.deepEqual(friend.state.round.run, { day: daily.day, official: false, target: { name: ana.name, score } });
  assert.deepEqual(courtOf(friend), courtOf(client));
  client.send({ type: "replay" });
  await client.until(() => client.state.round.number === 2 && client.state.round.phase === "active", "practice round");
  assert.equal(client.state.round.run.official, false);
  assert.equal(await refusal(server, { name: "Late", challenge: "0000000000" }), "challenge not found");
  assert.equal((await read(server, "/api/challenge?id=0000000000")).status, 404);

  const reserved = next(client.ws, "name_reserved");
  client.send({ type: "reserve_name", name: ana.name, key: ana.key });
  await reserved;
  return { id: run.id, score };
}

// Any finished round can be turned into a challenge on a court of its own.
async function sharedRound(server) {
  const player = await LiveClient.join(server, { room: `share-${tag.toLowerCase()}`, mode: "crown", name: "Sharer" });
  player.send({ type: "ability", ability: "dash" });
  await player.until(() => player.state.round.phase === "intermission", "round end", 12_000);
  const answer = next(player.ws, "shared");
  player.send({ type: "share" });
  player.send({ type: "share" });
  const { id } = await answer;
  const [one, two] = await Promise.all([1, 2].map(() => LiveClient.join(server, { challenge: id })));
  assert.equal(new Set(player.log.filter((message) => message.type === "shared").map((message) => message.id)).size, 1, "one link per round");
  assert.deepEqual(courtOf(one), courtOf(two));
  assert.equal(one.first.round.mode, "crown");
  assert.equal(one.first.round.run.target.name, "Sharer");
  assert(!("day" in one.first.round.run), "a shared round is not a daily challenge");
  return id;
}

async function recordsSurviveARestart() {
  const server = await serve(settings);
  const [{ id, score }, shared] = await Promise.all([dailyChallenge(server), sharedRound(server)]);
  const { body: board } = await read(server, "/api/leaderboard");
  assert(!board.entries.some((entry) => entry.name === ana.name), "runs stay out of the main leaderboard");
  await delay(400);
  await server.stop();
  servers.splice(servers.indexOf(server), 1);

  const restarted = await serve(settings);
  const again = await LiveClient.join(restarted, ana);
  assert.equal(again.state.round.run.official, false, "a restart does not give a second attempt");
  assert.equal((await read(restarted, `/api/daily?score=${id}`)).body.you.score, score);
  assert.equal((await read(restarted, `/api/challenge?id=${shared}`)).body.name, "Sharer");
  assert.equal(await refusal(restarted, { name: ana.name.toUpperCase(), key: newCode() }), "name reserved");
}

try {
  await Promise.all([recordsSurviveARestart(), iceSlidesTheWayTheClientPredicts(), goldRains(), turboRecharges(), eventsCanBeSwitchedOff()]);
  console.log("features regression ok: weekend events, daily challenge, shared scores, reserved names");
} finally {
  await Promise.all(servers.map((server) => server.stop()));
  await rm(data, { recursive: true, force: true });
}
