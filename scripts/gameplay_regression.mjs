// Plays short rounds of every mode against a real server and checks the rules
// through the public protocol only. Set TEST_DATABASE_URL to a disposable
// database to cover PostgreSQL persistence as well.
import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { next, startServer } from "./lib/test_server.mjs";

const server = await startServer({ ROUND_SECONDS: "10", INTERMISSION_SECONDS: "3", DATABASE_URL: process.env.TEST_DATABASE_URL || "" });
const collections = { players: "removedPlayers", orbs: "removedOrbs", powerups: "removedPowerups", hazards: "removedHazards", events: "removedEvents" };
let nextAddress = 1;

class Client {
  static async join(options = {}) {
    const client = new Client();
    client.state = {};
    client.events = new Map();
    client.log = [];
    client.rounds = [];
    client.ws = await server.open(`198.51.100.${nextAddress++}`);
    client.ws.on("message", (raw) => client.receive(JSON.parse(raw.toString())));
    const welcome = next(client.ws, "welcome");
    client.send({ type: "join", protocolVersion: 2, supports: ["snapshot_delta"], name: "Pilot", ...options });
    client.welcome = await welcome;
    client.id = client.welcome.id;
    await client.until(() => client.state.players, "first snapshot");
    return client;
  }
  send(message) { this.ws.send(JSON.stringify(message)); }
  receive(message) {
    if (message.type === "snapshot") this.state = message;
    else if (message.type === "snapshot_delta") {
      this.state.serverTimeMs = message.serverTimeMs;
      assert.equal(message.baseSnapshotId, this.state.snapshotId, "deltas must chain without gaps");
      for (const [key, removed] of Object.entries(collections)) {
        const items = new Map(this.state[key].map((item) => [item.id, item]));
        for (const id of message[removed]) items.delete(id);
        for (const item of message[key]) items.set(item.id, item);
        this.state[key] = [...items.values()];
      }
      for (const key of ["controlZone", "crown", "round", "results"]) if (key in message) this.state[key] = message[key];
      this.state.snapshotId = message.snapshotId;
    } else { this.log.push(message); return; }
    for (const event of this.state.events) this.events.set(event.id, event);
    this.onState?.();
  }
  get me() { return this.state.players.find((player) => player.id === this.id); }
  get map() { return this.welcome.maps.find((map) => map.id === this.state.round.map); }
  sawEvent(...types) { return [...this.events.values()].some((event) => types.includes(event.type)); }
  async until(check, what, timeoutMs = 5000) {
    const deadline = Date.now() + timeoutMs;
    while (!check()) {
      if (Date.now() > deadline) throw new Error(`timed out waiting for ${what}`);
      await delay(20);
    }
  }
  steer(x, y) {
    const { me } = this;
    if (!me || Date.now() - (this.steeredAt || 0) < 100) return;
    this.steeredAt = Date.now();
    let dx = x - me.x;
    let dy = y - me.y;
    const stuck = this.lastPosition && Math.hypot(me.x - this.lastPosition.x, me.y - this.lastPosition.y) < 3;
    if (stuck) this.detour = { until: Date.now() + 400, angle: Math.random() * Math.PI * 2 };
    if (this.detour?.until > Date.now()) [dx, dy] = [Math.cos(this.detour.angle), Math.sin(this.detour.angle)];
    this.lastPosition = { x: me.x, y: me.y };
    const length = Math.hypot(dx, dy) || 1;
    this.send({ type: "input", ax: dx / length, ay: dy / length });
  }
  chaseOrbs() {
    this.onState = () => {
      const { me } = this;
      if (!me || this.state.round.phase !== "active") return;
      const target = this.state.orbs.reduce((best, orb) => {
        const distance = Math.hypot(orb.x - me.x, orb.y - me.y);
        return !best || distance < best.distance ? { orb, distance } : best;
      }, null);
      if (target) this.steer(target.orb.x, target.orb.y);
    };
  }
}

async function cosmeticsEmotesAndAnalog() {
  const a = await Client.join({ room: "sandbox-one", color: 3, skin: "fox" });
  const b = await Client.join({ room: "sandbox-one", color: 99, skin: "<svg>" });
  assert.equal(a.me.color, "#37d67a");
  assert.equal(a.me.skin, "fox");
  assert.equal(b.me.skin, "plain", "unknown skins must not be echoed");
  assert.match(b.me.color, /^#[0-9a-f]{6}$/);

  const relayed = next(b.ws, "emote");
  a.send({ type: "emote", emote: "gg" });
  assert.deepEqual([(await relayed).id, b.log.at(-1).emote], [a.id, "gg"]);
  a.send({ type: "emote", emote: "hi" });
  a.send({ type: "emote", emote: "<b>" });
  await a.until(() => a.log.some((m) => m.message === "unknown emote"), "emote rejection");
  assert.equal(b.log.filter((m) => m.type === "emote").length, 1, "emotes have a cooldown");

  // Half a stick is half speed. Measured along the clearest direction.
  const clear = (dx, dy) => {
    const { me, map } = a;
    for (let d = 0; d < 260; d += 10) {
      const x = me.x + dx * d;
      const y = me.y + dy * d;
      if (x < 40 || y < 40 || x > map.width - 40 || y > map.height - 40) return d;
      if (map.obstacles.some((o) => x > o.x - 30 && x < o.x + o.w + 30 && y > o.y - 30 && y < o.y + o.h + 30)) return d;
    }
    return 260;
  };
  const travel = async (scale) => {
    const [dx, dy] = [[1, 0], [-1, 0], [0, 1], [0, -1]].sort((p, q) => clear(...q) - clear(...p))[0];
    a.send({ type: "input", ax: dx * scale, ay: dy * scale });
    await delay(150);
    const from = { ...a.me, t: a.state.serverTimeMs };
    await delay(600);
    const to = { ...a.me, t: a.state.serverTimeMs };
    assert(to.t > from.t, "snapshots keep arriving");
    a.send({ type: "input", ax: 0, ay: 0 });
    // A power-up on the way, or a bot's frost, changes the speed: measure again.
    if ([from, to].some((at) => at.boostMs || at.slowMs)) return null;
    return Math.hypot(to.x - from.x, to.y - from.y) / ((to.t - from.t) / 1000);
  };
  let half = null;
  for (let attempt = 0; half === null && attempt < 20; attempt++) half = await travel(0.5);
  assert(half !== null, "no measurement without effects");
  assert(half > 70 && half < 165, `half stick should move at about 117 units/s, got ${half.toFixed(0)}`);
  a.send({ type: "input", ax: 1e308, ay: -1e308 });
  await delay(200);
  assert(Number.isFinite(a.me.x) && Number.isFinite(a.me.y), "huge axes are clamped");
}

async function rushRoundsAndVoting() {
  const a = await Client.join({ name: "Runner" });
  assert.equal(a.welcome.mode, "rush");
  assert.equal(a.welcome.maps.length, 4);
  assert(a.state.controlZone && a.state.crown === null, "rush has a zone and no crown");
  a.chaseOrbs();
  // Only people who did something are recorded, and an orb is not guaranteed:
  // this client walks straight ahead and can get held up behind an obstacle.
  a.send({ type: "ability", ability: "dash" });
  await a.until(() => a.log.some((m) => m.type === "ability" && m.id === a.id), "own dash");
  await a.until(() => a.state.round.phase === "intermission", "round end", 20_000);
  assert(a.sawEvent("frenzy") && a.sawEvent("round_end"), "round events are delivered");
  const { results, round } = a.state;
  assert(results.standings.length >= 2 && results.awards.some((award) => award.key === "collector"));
  assert.deepEqual(results.standings.map((row) => row.score), results.standings.map((row) => row.score).sort((x, y) => y - x));
  assert.equal(results.standings.filter((row) => row.winner).length, 1);
  assert.equal(results.standings[0].score, round.lastWinner.score);

  const scores = () => JSON.stringify(a.state.players.map((player) => [player.id, player.score]).sort());
  const frozen = scores();
  const choice = Object.keys(round.votes).at(-1);
  assert(!(round.map in round.votes), "the current map is not offered again");
  a.send({ type: "vote", map: "moon" });
  a.send({ type: "vote", map: choice });
  a.send({ type: "ability", ability: "dash" });
  await a.until(() => a.state.round.votes?.[choice] === 1, "vote count");
  assert.equal(scores(), frozen, "scores are frozen during the intermission");
  await a.until(() => a.state.round.phase === "active", "next round");
  assert.equal(a.state.round.map, choice, "the voted map is played");
  assert.equal(a.state.results, null);
  assert(a.me.score < 30, "scores reset");
}

async function crownChangesHands() {
  const a = await Client.join({ room: "crown-duel", mode: "crown", name: "King" });
  const b = await Client.join({ room: "crown-duel", mode: "rush", name: "Thief" });
  assert.equal(b.welcome.mode, "crown", "the first player fixes the mode");
  assert(a.state.controlZone === null && a.state.crown, "crown mode has a crown and no zone");
  let paid = 0;
  let last = null;
  for (const client of [a, b]) {
    client.onState = () => {
      const { me, state } = client;
      if (!me || state.round.phase !== "active") return;
      const holder = state.players.find((player) => player.id === state.crown.holder);
      if (client === a && holder) {
        if (last?.id === holder.id && holder.score === last.score + 1) paid++;
        last = { id: holder.id, score: holder.score };
      }
      if (holder?.id === client.id) client.steer(me.x > 1000 ? 100 : 1900, 600);
      else {
        const target = holder || state.crown;
        client.steer(target.x, target.y);
        if (holder && Math.hypot(holder.x - me.x, holder.y - me.y) < 120 && !me.abilities.dashCooldownMs)
          client.send({ type: "ability", ability: "dash" });
      }
    };
  }
  await a.until(() => a.sawEvent("crown"), "crown pickup", 12_000);
  await a.until(() => paid >= 3, "crown income", 12_000);
  await a.until(() => a.sawEvent("crown_steal"), "crown steal", 30_000);
}

async function teamsStayBalanced() {
  const a = await Client.join({ room: "public-teams", name: "Coral" });
  const b = await Client.join({ room: "public-teams", name: "Sky" });
  assert.equal(a.welcome.mode, "teams");
  await b.until(() => b.state.players.length === 4, "bots");
  assert.notEqual(a.me.team, b.me.team, "two humans face each other");
  assert.equal(b.state.players.filter((player) => player.team === 0).length, 2);
  for (const player of b.state.players) assert.equal(player.color, ["#ff5a4e", "#4aa8ff"][player.team]);
  // Points of players who left stay with their team as a constant carry.
  const carry = ({ state }) => [0, 1].map((team) => state.round.teams[team] -
    state.players.filter((player) => player.team === team).reduce((sum, player) => sum + player.score, 0));
  const carried = carry(a);
  assert(carried.every((points) => points >= 0));
  a.chaseOrbs();
  b.chaseOrbs();
  await a.until(() => a.state.round.phase === "intermission", "team round end", 20_000);
  const { round, results } = a.state;
  assert.deepEqual(carry(a), carried, "team score is the sum of its players plus the carry");
  if (round.teams[0] !== round.teams[1]) {
    const winner = round.teams[0] > round.teams[1] ? 0 : 1;
    assert.equal(round.lastWinner.team, winner);
    for (const row of results.standings) assert.equal(row.winner, row.team === winner, "the whole team wins");
  }
  const { matches } = await (await fetch(`${server.base}/api/matches?room=public-teams`)).json();
  assert.equal(matches[0].mode, "teams");
}

try {
  await Promise.all([cosmeticsEmotesAndAnalog(), rushRoundsAndVoting(), crownChangesHands(), teamsStayBalanced()]);
  const rooms = await (await fetch(`${server.base}/api/rooms`)).json();
  assert.deepEqual(rooms.rooms.filter((room) => room.listed).map((room) => room.mode).sort(), ["crown", "rush", "teams"]);
  assert(!JSON.stringify(rooms).includes("crown-duel"), "private rooms stay hidden");
  const board = async (query) => (await fetch(`${server.base}/api/leaderboard?${query}`)).json();
  for (const query of ["period=day", "period=week&room=public", "period=all", ""]) {
    const { source, entries } = await board(query);
    assert.equal(source, process.env.TEST_DATABASE_URL ? "postgresql" : "json");
    assert(entries.some((entry) => entry.name === "Runner" && entry.rounds >= 1), `finished rounds reach the leaderboard (${query})`);
  }
  const history = await (await fetch(`${server.base}/api/matches`)).json();
  assert(history.matches.some((match) => match.mode === "rush" && match.map), "matches carry mode and map");
  assert.equal((await fetch(`${server.base}/api/leaderboard?period=1;drop`)).status, 400);
  console.log("gameplay regression ok: rush, voting, crown, teams, emotes, cosmetics, analog input, leaderboards");
} finally {
  await server.stop();
}
