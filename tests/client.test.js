import assert from "node:assert/strict";
import { beforeEach, test } from "node:test";

// Just enough of a browser for the modules that touch it while loading.
const memory = () => {
  const values = new Map();
  return { getItem: (key) => values.get(key) ?? null, setItem: (key, value) => values.set(key, value), removeItem: (key) => values.delete(key), clear: () => values.clear() };
};
Object.defineProperty(globalThis, "localStorage", { value: memory(), configurable: true });
Object.defineProperty(globalThis, "sessionStorage", { value: memory(), configurable: true });

const { applyDelta, collides, dashPlayer, movePlayer, sampleTrack, standings, stateFromSnapshot } = await import("../public/js/world.js");
const { Match } = await import("../public/js/match.js");
const { Progress, achievements, challengesFor, dayKey, levelFor } = await import("../public/js/progress.js");
const { formatTime, ordinal, t } = await import("../public/js/i18n.js");
const storage = await import("../public/js/storage.js");
const { changeCode, dailyResult, formatCode, isReserved, parseCode, playerCode, saveDailyResult } = await import("../public/js/player.js");

const rules = { playerRadius: 22, speed: 235, boostMultiplier: 1.4, frostMultiplier: 0.6, crownMultiplier: 0.9, magnetRadius: 260, dashDistance: 160, dashCooldownMs: 2600, shieldCooldownMs: 10000, magnetCooldownMs: 12000 };
const map = { id: "center", width: 2000, height: 1200, obstacles: [{ x: 300, y: 100, w: 100, h: 200 }] };
const player = (id, extra = {}) => ({ id, name: id, x: 100, y: 100, score: 0, abilities: {}, ...extra });
const snapshot = (extra = {}) => ({
  type: "snapshot", snapshotId: 1, serverTimeMs: 1000, players: [player("me"), player("rival", { x: 600 })],
  orbs: [{ id: "o1", x: 5, y: 5 }], powerups: [], hazards: [], events: [], round: { id: "r1", phase: "active", map: "center", mode: "rush" }, controlZone: null, crown: null, results: null, ...extra
});
const welcome = { id: "me", room: "public", rules, maps: [map], world: map };

test("deltas update, remove and reject out-of-order data", () => {
  const state = stateFromSnapshot(snapshot());
  assert.equal(applyDelta(state, { baseSnapshotId: 7, snapshotId: 8, players: [] }), false);
  assert.equal(applyDelta(state, { baseSnapshotId: 1, snapshotId: 2, players: [player("me", { score: 5 })], removedPlayers: ["rival"], removedOrbs: ["o1"], crown: { holder: "me" } }), true);
  assert.deepEqual([state.players.size, state.players.get("me").score, state.orbs.size, state.crown.holder, state.round.id], [1, 5, 0, "me", "r1"]);
  assert.equal(applyDelta(state, { baseSnapshotId: 2, snapshotId: 3, crown: null }), true);
  assert.equal(state.crown, null);
  assert.equal(applyDelta(null, { baseSnapshotId: 1 }), false);
});

test("movement stops at walls, slides along them and respects the court", () => {
  const moving = { speed: 235, radius: 22, phasing: false };
  assert.equal(collides(map, 290, 150, 22), true);
  assert.equal(collides(map, 270, 150, 22), false);
  const blocked = movePlayer({ x: 277, y: 150 }, { x: 1, y: 1 }, 0.05, map, moving);
  assert.equal(blocked.x, 277);
  assert.ok(blocked.y > 150);
  assert.ok(movePlayer({ x: 277, y: 150 }, { x: 1, y: 0 }, 0.05, map, { ...moving, phasing: true }).x > 277);
  assert.equal(movePlayer({ x: 23, y: 600 }, { x: -1, y: 0 }, 1, map, moving).x, 22);
  const diagonal = movePlayer({ x: 1000, y: 600 }, { x: 1, y: 1 }, 1, map, moving);
  assert.ok(Math.abs(Math.hypot(diagonal.x - 1000, diagonal.y - 600) - 235) < 1e-6);
});

test("on ice the velocity follows the input slowly and walls stop it", () => {
  const ice = { speed: 235, radius: 22, phasing: false, grip: 2.4 };
  const puck = { x: 1000, y: 600 };
  for (let i = 0; i < 20; i++) movePlayer(puck, { x: 1, y: 0 }, 0.05, map, ice);
  assert.ok(puck.vx > 200 && puck.vx < 235, `one second gets close to full speed, got ${puck.vx}`);
  const turning = puck.x;
  movePlayer(puck, { x: -1, y: 0 }, 0.05, map, ice);
  assert.ok(puck.x > turning, "a turn starts with a slide");
  for (const seconds of [1 / 60, 1 / 20]) {
    const still = movePlayer({ x: 1000, y: 600, vx: 235, vy: 0 }, { x: 0, y: 0 }, seconds, map, ice);
    assert.ok(Math.abs(still.vx - 235 * Math.exp(-2.4 * seconds)) < 1e-9, "the slide does not depend on the frame rate");
  }
  assert.equal(movePlayer({ x: 277, y: 150, vx: 235, vy: 0 }, { x: 1, y: 0 }, 0.05, map, ice).vx, 0);
});

test("a dash ends in front of a wall and passes it with a shield", () => {
  const right = { x: 1, y: 0 };
  assert.ok(dashPlayer({ x: 240, y: 150 }, right, map, { radius: 22, phasing: false, dashDistance: 160 }).x <= 278);
  assert.equal(dashPlayer({ x: 240, y: 150 }, right, map, { radius: 22, phasing: true, dashDistance: 160 }).x, 400);
});

test("other players glide between samples but respawns do not", () => {
  const track = [{ t: 0, x: 0, y: 0 }, { t: 100, x: 10, y: 20 }, { t: 200, x: 900, y: 20 }];
  assert.deepEqual({ ...sampleTrack(track, 50) }, { x: 5, y: 10 });
  assert.equal(sampleTrack(track, 150).x, 900);
  assert.equal(sampleTrack(track, -5).x, 0);
  assert.equal(sampleTrack(track, 999).x, 900);
});

test("standings sort by score, then by name", () => {
  assert.deepEqual(standings([player("b", { score: 5 }), player("a", { score: 5 }), player("c", { score: 9 })]).map((entry) => entry.id), ["c", "a", "b"]);
});

test("a match predicts its own player and asks for a resync when a delta is lost", () => {
  const match = new Match(welcome);
  match.rtt = 0;
  assert.deepEqual(match.receive(snapshot(), 0).events, []);
  match.setInput({ x: 1, y: 0 }, 1);
  const view = match.frame(100, 0.1);
  const own = view.players.find((entry) => entry.me);
  assert.ok(Math.abs(own.x - 123.5) < 0.01, `predicted ${own.x}`);
  assert.equal(view.players.find((entry) => entry.id === "rival").x, 600);
  assert.equal(match.receive({ type: "snapshot_delta", baseSnapshotId: 9, snapshotId: 10, serverTimeMs: 1100 }, 100), null);
});

test("a match reports gained points, new events and the end of a round once", () => {
  const match = new Match(welcome);
  match.receive(snapshot({ events: [{ id: 4, type: "join" }] }), 0);
  const scored = match.receive({ type: "snapshot_delta", baseSnapshotId: 1, snapshotId: 2, serverTimeMs: 1050, players: [player("me", { score: 15 })], removedOrbs: ["o1"], events: [{ id: 5, type: "quest" }] }, 50);
  assert.deepEqual([scored.scoreGain, scored.takenOrbs.length, scored.events.map((event) => event.id), scored.roundEnded], [15, 1, [5], false]);
  const round = { id: "r1", phase: "intermission", map: "center", mode: "rush" };
  assert.equal(match.receive({ type: "snapshot_delta", baseSnapshotId: 2, snapshotId: 3, serverTimeMs: 1100, round }, 100).roundEnded, true);
  assert.equal(match.receive({ type: "snapshot_delta", baseSnapshotId: 3, snapshotId: 4, serverTimeMs: 1150, round }, 150).roundEnded, false);
});

test("a dash shows at once, respects its cooldown and does not run during intermission", () => {
  const match = new Match(welcome);
  match.receive(snapshot(), 1000);
  match.setInput({ x: 0, y: 1 }, 1000);
  assert.equal(match.dash(1001), true);
  assert.ok(Math.abs(match.predicted.y - 260) < 0.01);
  assert.equal(match.dash(1100), false);
  // Snapshots from before the dash keep it; the first one after it does not add it again.
  match.setInput({ x: 0, y: 0 }, 1002);
  const travelled = (y, dashCooldownMs) => {
    match.receive(snapshot({ players: [player("me", { y, abilities: { dashCooldownMs } })] }), 1120);
    return match.predicted.y;
  };
  assert.ok(Math.abs(travelled(100, 0) - 260) < 1);
  assert.ok(Math.abs(travelled(260, 2500) - 260) < 1);
  match.receive(snapshot({ round: { id: "r1", phase: "intermission", map: "center" } }), 2000);
  assert.equal(match.dash(3000), false);
});

const day = new Date(2026, 11, 29, 12);
const round = (extra = {}) => ({ score: 120, orbs: 12, steals: 2, crown: 0, zone: 10, won: true, mode: "rush", combo: 4, ...extra });
beforeEach(() => {
  for (const key of ["vix.profile.v2", "vix.progress.v1"]) storage.local.removeItem(key);
  storage.session.removeItem("vix.rounds.v2");
});

test("a finished round counts once, even after a reload", () => {
  const progress = new Progress();
  const summary = progress.finishRound("r1:me", round(), day);
  assert.ok(summary.xp >= 20 + 60 + 50);
  assert.deepEqual(summary.earned.map((item) => item.id), ["first", "win", "hundred"]);
  assert.equal(progress.finishRound("r1:me", round(), day), null);
  const reloaded = new Progress();
  assert.equal(reloaded.finishRound("r1:me", round(), day), null);
  assert.deepEqual([reloaded.profile.rounds, reloaded.profile.wins, reloaded.profile.best, reloaded.profile.orbs], [1, 1, 120, 12]);
});

test("streaks grow on consecutive days and restart after a gap", () => {
  const progress = new Progress();
  const on = (date) => { progress.finishRound(`r-${date}`, round(), new Date(2026, 11, date, 12)); return progress.streak(new Date(2026, 11, date, 12)); };
  assert.deepEqual([on(27), on(28), on(28.5 | 0), on(29)], [1, 2, 2, 3]);
  assert.equal(progress.streak(new Date(2026, 11, 30, 12)), 3);
  assert.equal(progress.streak(new Date(2026, 11, 31, 12)), 0);
  assert.equal(on(31), 1);
});

test("challenges are shared by everyone, unique and paid once", () => {
  for (let i = 1; i <= 365; i++) {
    const ids = challengesFor(dayKey(new Date(2027, 0, i))).map((challenge) => challenge.id);
    assert.equal(new Set(ids).size, 3);
    assert.deepEqual(ids, challengesFor(dayKey(new Date(2027, 0, i))).map((challenge) => challenge.id));
  }
  const progress = new Progress();
  const everything = round({ score: 500, orbs: 90, steals: 30, crown: 300, zone: 300, combo: 9, mode: "teams" });
  const done = ["a", "b", "c"].flatMap((key) => progress.finishRound(key, everything, day).completed.map((challenge) => challenge.id));
  assert.equal(done.length, 3);
  assert.equal(new Set(done).size, 3);
  assert.ok(progress.challenges(day).every((challenge) => challenge.done));
  assert.ok(progress.challenges(new Date(2026, 11, 30, 12)).every((challenge) => challenge.value === 0));
});

test("levels follow experience and unlock patterns", () => {
  assert.deepEqual([levelFor(0).level, levelFor(119).level, levelFor(120).level, levelFor(360).level], [1, 1, 2, 3]);
  const progress = new Progress();
  assert.equal(progress.skinUnlocked("fox"), false);
  progress.profile.xp = 60 * 10 * 9;
  assert.equal(progress.skinUnlocked("fox"), true);
  assert.equal(progress.skinUnlocked("__proto__"), false);
});

test("damaged and older profiles load safely", () => {
  storage.local.setItem("vix.profile.v2", JSON.stringify({ xp: -5, best: "9", wins: 1e99, daily: "x", lastDay: 4 }));
  const damaged = new Progress();
  assert.deepEqual([damaged.profile.xp, damaged.profile.best, damaged.profile.wins, damaged.level.level], [0, 0, 0, 1]);
  assert.ok(damaged.finishRound("r", round({ score: NaN, orbs: -4 }), day).xp > 0);
  storage.local.setItem("vix.profile.v2", "{broken");
  storage.local.setItem("vix.progress.v1", JSON.stringify({ best: 60, points: 200, rounds: 4, wins: 1 }));
  const carried = new Progress();
  assert.deepEqual([carried.profile.best, carried.profile.rounds, carried.profile.xp], [60, 4, 100 + 80 + 50]);
  assert.equal(achievements.length, new Set(achievements.map((item) => item.id)).size);
});

test("blocked storage keeps values for the page", () => {
  Object.defineProperty(globalThis, "localStorage", { get() { throw new Error("blocked"); }, configurable: true });
  storage.local.setItem("key", 5);
  assert.equal(storage.local.getItem("key"), "5");
  storage.local.removeItem("key");
  assert.equal(storage.local.getItem("key"), null);
  assert.equal(storage.readJson(storage.local, "missing"), null);
  Object.defineProperty(globalThis, "localStorage", { value: memory(), configurable: true });
});

test("text helpers fill placeholders and format numbers", () => {
  assert.equal(t("{name} stole {n} from {target}", { name: "A", n: 0 }), "A stole 0 from {target}");
  assert.deepEqual([1, 2, 3, 4, 11, 21].map(ordinal), ["1st", "2nd", "3rd", "4th", "11th", "21st"]);
  assert.deepEqual([formatTime(180), formatTime(5.9), formatTime(-3), formatTime(undefined)], ["3:00", "0:05", "0:00", "0:00"]);
});

test("the player code is created once and accepts what people type", () => {
  const code = playerCode();
  assert.match(code, /^[0-9A-HJKMNP-TV-Z]{20}$/);
  assert.equal(playerCode(), code);
  assert.match(formatCode(code), /^\w{5}-\w{5}-\w{5}-\w{5}$/);
  assert.equal(parseCode(` ${formatCode(code).toLowerCase()} `), code);
  assert.equal(parseCode("oooooiiiiilllll00000"), "00000111111111100000");
  for (const wrong of [null, "", "7KQ2M", `${code}0`, `${code.slice(1)}U`]) assert.equal(parseCode(wrong), null);
});

test("another code forgets the names of the previous one", () => {
  storage.local.setItem("vix.names", JSON.stringify(["Ana-Maria"]));
  assert.ok(isReserved("ana maria") && !isReserved("Ana") && !isReserved(""));
  changeCode(playerCode());
  assert.ok(isReserved("Ana-Maria"));
  changeCode("0".repeat(20));
  assert.equal(playerCode(), "0".repeat(20));
  assert.ok(!isReserved("Ana-Maria"));
});

test("practice and older days do not replace today's result", () => {
  assert.deepEqual(dailyResult(), {});
  saveDailyResult({ day: "2026-12-30" });
  saveDailyResult({ day: "2026-12-30", id: "abc", score: 40 });
  saveDailyResult({ day: "2026-12-30" });
  saveDailyResult({ day: "2026-12-29" });
  assert.deepEqual(dailyResult(), { day: "2026-12-30", id: "abc", score: 40 });
  saveDailyResult({ day: "2026-12-31" });
  assert.deepEqual(dailyResult(), { day: "2026-12-31" });
});
