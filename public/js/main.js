import { AttractScene } from "./attract.js";
import { getVolume, play, setVolume, unlock } from "./audio.js";
import { Daily } from "./daily.js";
import { $, openDialog, setText, toast } from "./dom.js";
import { emotes, eventNames, eventRules, Hud, modeNames } from "./hud.js";
import { formatNumber, ordinal, t } from "./i18n.js";
import { Input } from "./input.js";
import { challengeLink, Lobby, officialRooms, roomLink } from "./lobby.js";
import { Match } from "./match.js";
import { Connection } from "./net.js";
import { playerCode } from "./player.js";
import { Progress } from "./progress.js";
import { Renderer } from "./render.js";
import { shareLink, shareResult } from "./share.js";
import { local, readJson, session } from "./storage.js";

const minInputGapMs = 75;
const heartbeatMs = 250;
const activeKey = "vix.active";
const serverErrors = {
  "arena full": "This room is full. Try another mode or create a private room.",
  "too many active rooms": "Too many rooms are open right now. Try a public match.",
  "too many rooms from your network": "You already have too many private rooms open. Close one and try again.",
  "too many spectators": "Too many people are watching this room.",
  "joining too fast": "Too many attempts. Wait a few seconds.",
  "chat rate limit": "You are writing too fast. Wait a second.",
  "name reserved": "This name is reserved. Choose another one, or enter its player code in your profile.",
  "challenge not found": "This challenge has expired. Try the one of the day.",
  "nothing to share": "Play a round first, then challenge your friends.",
  "too many shared results": "You have shared enough results for today."
};

const progress = new Progress();
const renderer = new Renderer($("arena"));
const scene = new AttractScene();
let wanted = null; // What the player asked to join; null while in the lobby.
let match = null;
let sent = { x: 0, y: 0, at: 0, seq: 0 };
let watching = null;
let maxCombo = 0;
let lastResult = null;
let passedTarget = false;
let coachStep = 0;
let wakeLock = null;

const input = new Input({ surface: $("arena"), stick: $("stick"), knob: $("knob"), onAbility: useAbility, onEmote: sendEmote, onKey: hotkey });
const hud = new Hud({
  onAbility: useAbility,
  onEmote: sendEmote,
  onChat: (message) => connection.send({ type: "chat", message }),
  onVote: (map) => connection.send({ type: "vote", map })
});
const connection = new Connection({ onMessage: receive, onStatus: showStatus });
const redirecting = Lobby.redirectToLanguage();
const lobby = new Lobby({ progress, onPlay: enter });
const daily = new Daily({
  onPlay: () => { lobby.remember(); enter({ challenge: "daily" }); },
  isVisible: () => !match && !document.hidden
});
const official = (room) => Object.values(officialRooms).includes(room);
const resumeKey = (room) => `vix.resume.${room}`;

// ---- Joining and leaving

// `room` for a match with others, `challenge` for a run on a shared court.
function enter({ room, mode, spectate = false, invited = false, challenge }) {
  unlock();
  lobby.error("");
  lobby.busy(t("Connecting…"));
  wanted = { room, mode, spectate, invited, challenge };
  connection.start(joinMessage);
}

function joinMessage() {
  const { room, mode, spectate, challenge } = wanted;
  return {
    type: "join", protocolVersion: 2, supports: ["snapshot_delta"], room, mode, spectate, challenge,
    name: lobby.name, key: playerCode(), color: lobby.color, skin: lobby.skin, resume: session.getItem(resumeKey(room)) || undefined
  };
}

function showStatus(status, attempts = 0) {
  if (match) hud.connection(status === "online" ? "" : t("Connection lost. Reconnecting…"));
  else if (status === "reconnecting" && attempts >= 3) fail("Could not reach the server. Check your connection and try again.");
}

function fail(message) {
  leave();
  lobby.error(t(message));
}

function start(welcome) {
  const first = !match;
  match = new Match(welcome);
  if (welcome.resumeToken) session.setItem(resumeKey(welcome.room), welcome.resumeToken);
  wanted.mode = welcome.mode;
  wanted.room = welcome.room;
  wanted.spectate = match.spectator;
  session.setItem(activeKey, JSON.stringify({ room: wanted.room, mode: wanted.mode, spectate: wanted.spectate, challenge: wanted.challenge }));
  sent = { x: 0, y: 0, at: 0, seq: 0 };
  hud.connection("");
  $("spectatorBar").hidden = !match.spectator;
  document.body.classList.toggle("spectating", match.spectator);
  input.active = !match.spectator;
  if (!first) return;

  hud.reset();
  renderer.reset();
  watching = null;
  maxCombo = 0;
  passedTarget = false;
  lastResult = null;
  lobby.active = false;
  $("lobby").hidden = true;
  $("hud").hidden = false;
  document.body.classList.replace("in-lobby", "in-match");
  scrollTo(0, 0);
  const { challenge } = wanted;
  history.replaceState(null, "", challenge && challenge !== "daily" ? challengeLink(challenge)
    : challenge || official(wanted.room) ? location.pathname : roomLink(wanted.room));
  coachStep = match.spectator || local.getItem("vix.coached") ? coachSteps.length : 0;
  if (wanted.invited) shareLink(roomLink(wanted.room)).then(toast);
  navigator.wakeLock?.request("screen").then((lock) => { wakeLock = lock; }, () => {});
}

function leave() {
  const played = Boolean(match);
  const { round } = match?.state || {};
  if (round?.run?.official && round.phase === "active" && match.me?.score) daily.finished({ day: round.run.day, score: match.me.score });
  if (wanted) session.removeItem(resumeKey(wanted.room));
  session.removeItem(activeKey);
  connection.stop();
  wanted = null;
  match = null;
  input.active = false;
  input.reset();
  wakeLock?.release().catch(() => {});
  wakeLock = null;
  $("hud").hidden = true;
  $("lobby").hidden = false;
  document.body.classList.remove("spectating", "chatting");
  document.body.classList.replace("in-match", "in-lobby");
  // After a refused join the invitation stays, so that it can be tried again.
  if (played) lobby.setInvite(null);
  lobby.busy("");
  lobby.active = true;
  lobby.renderProfile();
  lobby.refreshRooms();
  lobby.loadBoard(lobby.period);
  // The server ends the round first.
  if (round?.run?.day) setTimeout(() => daily.load(), 400);
  renderer.reset();
}

// ---- Server messages

function receive(message) {
  switch (message.type) {
    case "welcome": start(message); break;
    case "snapshot":
    case "snapshot_delta": snapshot(message); break;
    case "pong":
      if (match && message.t) match.rtt += (performance.now() - message.t - match.rtt) * 0.25;
      break;
    case "chat": hud.addChat(message.from, message.message); break;
    case "chat_history": for (const entry of message.messages) hud.addChat(entry.from, entry.message, false); break;
    case "emote": showEmote(message); break;
    case "ability": showAbility(message); break;
    case "error":
      if (!match) fail(serverErrors[message.message] || message.message);
      else if (serverErrors[message.message]) toast(t(serverErrors[message.message]));
      break;
    case "shared":
      if (!lastResult) break;
      lastResult.link = challengeLink(message.id);
      share();
      break;
    default: break;
  }
}

function snapshot(message) {
  if (!match) return;
  const now = performance.now();
  const secondsBefore = match.state?.round.secondsRemaining;
  const changes = match.receive(message, now);
  if (!changes) { connection.send({ type: "resync" }); return; }
  const { me } = match;
  const { round } = match.state;
  if (me) maxCombo = Math.max(maxCombo, me.combo || 0);

  for (const orb of changes.takenOrbs) renderer.burst(orb.x, orb.y, orb.color, orb.golden ? 26 : 7, orb.golden ? 260 : 150);
  if (changes.scoreGain > 0 && match.predicted) {
    const { x, y } = match.predicted;
    renderer.float(x, y - 44, me.combo > 1 ? `+${changes.scoreGain} ×${me.combo}` : `+${changes.scoreGain}`, "#dcff3c", 22 + Math.min(12, changes.scoreGain / 2));
    if (changes.takenOrbs.length) play("orb", me.combo || 1);
    advanceCoach("score");
  }
  for (const event of changes.events) handleEvent(event);
  if (secondsBefore === undefined && round.event) hud.announce(t(eventRules[round.event]), "gold", 5000);
  if (round.run) followRun(round.run, secondsBefore === undefined || changes.roundStarted);
  if (changes.roundStarted) {
    hud.hideResults();
    maxCombo = 0;
    if (!round.run) hud.announce([t("Round {n}", { n: round.number }), t(match.map.name), round.event && t(eventNames[round.event])].filter(Boolean).join(" · "));
    play("start");
  }
  if (changes.roundEnded) finishRound();
  else if (match.state.results && lastResult?.id !== round.id && !changes.roundStarted) {
    lastResult = { id: round.id };
    hud.showResults(match, null);
  }
  if (round.phase === "active" && round.secondsRemaining !== secondsBefore && round.secondsRemaining <= 5 && round.secondsRemaining > 0) play("tick");
  hud.update(match);
}

function followRun({ day, official: counts, target }, started) {
  const own = target?.name === match.me?.name;
  if (started) {
    passedTarget = false;
    if (day && !counts) daily.finished({ day });
    const rule = !day ? "" : t(counts ? "This round counts" : "Practice round");
    const goal = target ? t("To beat: {name}, {n}", { name: target.name, n: formatNumber(target.score) }) : "";
    hud.announce([rule, goal].filter(Boolean).join(". "), "gold", 5000);
  }
  if (!target || passedTarget || !(match.me?.score > target.score)) return;
  passedTarget = true;
  hud.announce(own ? t("You passed your own score!") : t("You passed {name}!", { name: target.name }), "gold");
  play("golden");
}

const isMe = (event) => match.id && event.actorId === match.id;

function handleEvent(event) {
  const { actor: name, target, value: n } = event;
  const mine = isMe(event);
  const { me } = match;
  switch (event.type) {
    case "join": if (!mine) hud.note(t("{name} joined", { name })); break;
    case "rejoin": if (!mine) hud.note(t("{name} is back", { name })); break;
    case "bump": {
      hud.note(t("{name} stole {n} from {target}", { name, n, target }));
      const hit = [...match.state.players.values()].find((player) => player.name === target);
      if (hit) renderer.burst(hit.x, hit.y, hit.color, 16, 240);
      if (mine) { play("steal"); renderer.bump(5); }
      else if (me?.name === target) {
        play("hit");
        renderer.bump(14);
        navigator.vibrate?.(60);
        hud.announce(t("{name} stole {n} points from you", { name, n }), "bad");
      }
      break;
    }
    case "crown": hud.note(t("{name} has the crown", { name })); if (mine) wearCrown(); break;
    case "crown_steal": hud.note(t("{name} took the crown from {target}", { name, target })); if (mine) wearCrown(); break;
    case "golden": hud.announce(t("Golden star on the court: {n} points", { n }), "gold"); play("golden"); break;
    case "golden_taken": hud.note(t("{name} took the golden star", { name })); if (mine) play("golden"); break;
    case "zone_move": hud.announce(t("The zone moved")); break;
    case "frenzy": hud.announce(t("Last {n} seconds: balls count double", { n: match.state.round.secondsRemaining }), "gold"); play("frenzy"); break;
    case "quest": if (mine) { hud.note(t("Orb run complete: +{n}", { n })); play("quest"); } break;
    case "powerup":
      if (mine) {
        play(target === "frost" ? "frost" : "powerup");
        hud.announce(t({ double: "Double points", speed: "Speed", frost: "Rivals frozen" }[target] || target));
      }
      break;
    case "bots_up": hud.note(t("The bots play harder now")); break;
    case "bots_down": hud.note(t("The bots ease off")); break;
    case "hazard": if (mine) { play("hazard"); renderer.bump(4); renderer.float(match.predicted.x, match.predicted.y - 44, `−${n}`, "#ff8a80"); } break;
    default: break;
  }
}

function wearCrown() {
  play("crown");
  hud.announce(t("You have the crown. Run!"), "gold");
  advanceCoach("crown");
}

function finishRound() {
  const { round, results } = match.state;
  if (!results) return;
  const mine = results.standings.find((row) => row.id === match.id);
  let summary = null;
  const { run } = results;
  if (mine) {
    summary = progress.finishRound(`${round.id}:${match.id}`, { ...mine, won: mine.winner, mode: round.mode, combo: maxCombo });
    lastResult = {
      id: round.id, name: mine.name, score: mine.score,
      place: run?.rank ? t("{rank} of {total} today", { rank: ordinal(run.rank), total: formatNumber(run.players) })
        : `${ordinal(results.standings.indexOf(mine) + 1)} ${t("of {n}", { n: results.standings.length })}`,
      link: run?.id && challengeLink(run.id), won: mine.winner, color: mine.color, skin: mine.skin, mode: t(modeNames[round.mode]), map: round.map
    };
  } else lastResult = { id: round.id };
  if (run?.official && run.id && mine) daily.finished({ day: run.day, id: run.id, score: mine.score });
  hud.showResults(match, summary);
  play(mine?.winner ? "win" : "end");
  if (!summary) return;
  for (const challenge of summary.completed) toast(t("Goal done: {text}", { text: t(challenge.text, { n: challenge.goal }) }));
  for (const item of summary.earned) toast(t("Achievement: {title}", { title: t(item.title) }));
  if (summary.levelUp) toast(t(summary.unlockedSkins.length ? "Level {n}! New pattern unlocked" : "Level {n}", { n: summary.levelUp }));
  lobby.renderProfile();
}

function showEmote({ id, emote }) {
  const player = match?.state?.players.get(id);
  const label = emotes.find(([key]) => key === emote)?.[1];
  if (!player || !label || hud.muted.has(player.name)) return;
  renderer.emote(id, t(label), performance.now());
  play("emote");
}

function showAbility({ id, ability }) {
  if (!match || id === match.id) return;
  const player = match.state?.players.get(id);
  if (player && ability === "dash") renderer.burst(player.x, player.y, "#ffffff", 6, 120);
}

// ---- Player actions

function useAbility(ability) {
  if (!match?.me || match.state.round.phase !== "active" || match.me.abilities[`${ability}CooldownMs`]) return;
  const now = performance.now();
  // The dash follows the direction the server knows about.
  if (ability === "dash") { sendInput(now, true); if (!match.dash(now)) return; }
  connection.send({ type: "ability", ability });
  play(ability);
  if (ability === "dash") {
    renderer.burst(match.predicted.x, match.predicted.y, "#ffffff", 8, 140);
    advanceCoach("dash");
  }
  if (matchMedia("(pointer: coarse)").matches) navigator.vibrate?.(12);
}

function sendEmote(index) { if (match?.me && emotes[index]) connection.send({ type: "emote", emote: emotes[index][0] }); }

function hotkey(event) {
  if (event.code === "Enter" || event.code === "KeyT") { event.preventDefault(); hud.toggleChat(true); }
  else if (event.code === "Escape") openMenu();
  else if (event.code === "KeyM") changeVolume(getVolume() ? 0 : 0.6);
}

function sendInput(now, force = false) {
  if (!match?.me) return;
  const { x, y } = input.vector();
  const changed = x !== sent.x || y !== sent.y;
  const idle = !x && !y;
  if (!force && (changed ? now - sent.at < minInputGapMs : idle || now - sent.at < heartbeatMs)) return;
  sent = { x, y, at: now, seq: sent.seq + 1 };
  match.setInput(sent, now);
  connection.send({ type: "input", ax: x, ay: y, seq: sent.seq });
}

document.addEventListener("visibilitychange", () => { if (document.hidden && match) sendInput(performance.now(), true); });

// ---- First-round hints

const coarse = matchMedia("(pointer: coarse)").matches;
const coachSteps = [
  { until: "move", text: coarse ? "Drag with your left thumb" : "Move with WASD or the arrow keys" },
  { until: "score", text: "Run over the balls to score" },
  { until: "crown", text: "Take the crown and keep it", mode: "crown" },
  { until: "dash", text: "Dash into a rival to steal points" }
];
function advanceCoach(done) {
  const step = coachSteps[coachStep];
  if (!step || (done && step.until !== done)) return;
  if (done) coachStep++;
  while (coachSteps[coachStep]?.mode && coachSteps[coachStep].mode !== wanted?.mode) coachStep++;
  const next = coachSteps[coachStep];
  hud.coach(next ? t(next.text) : "");
  if (!next) local.setItem("vix.coached", "1");
}

// ---- Frame loop

let lastFrame = performance.now();
let slowFrames = 0;
function frame(now) {
  requestAnimationFrame(frame);
  const elapsed = now - lastFrame;
  lastFrame = now;
  const seconds = Math.min(0.1, Math.max(0, elapsed / 1000));
  adaptQuality(elapsed);

  if (match?.state) {
    sendInput(now);
    const view = match.frame(now, seconds);
    const focus = focusPoint(view);
    renderer.draw(view, focus, now, seconds);
    if (Math.floor(now / 100) !== Math.floor((now - elapsed) / 100)) hud.minimap(view);
    if (coachStep < coachSteps.length) advanceCoach(sent.x || sent.y ? "move" : undefined);
  } else if (!match && scrollY < innerHeight && !document.hidden) {
    const view = scene.frame(renderer.reducedMotion ? 0 : seconds, (player, orb) => renderer.burst(orb.x, orb.y, orb.color, 6, 130));
    // Keep the action clear of the headline and the form.
    renderer.draw(view, { x: view.map.width / 2 + Math.sin(now / 9000) * 260, y: view.map.height / 2 + Math.cos(now / 11000) * 160 }, now, seconds);
  }
}

function focusPoint(view) {
  const me = view.players.find((player) => player.me);
  if (me) return me;
  const [leader] = match.standings;
  const target = view.players.find((player) => player.id === watching) || view.players.find((player) => player.id === leader?.id);
  setText($("spectatorLabel"), target ? t("Watching {name}", { name: target.name }) : t("Waiting for players"));
  return target || { x: view.map.width / 2, y: view.map.height / 2 };
}

// Slow devices trade resolution for smoothness.
function adaptQuality(elapsed) {
  if (elapsed > 400) return;
  slowFrames = Math.max(0, slowFrames + (elapsed > 26 ? 1 : -0.5));
  if (slowFrames < 90 || renderer.pixelCap <= 1) return;
  slowFrames = 0;
  renderer.pixelCap = renderer.pixelCap > 1.5 ? 1.5 : 1;
  renderer.resize();
}

// ---- Menus

function openMenu() {
  const { run } = match?.state?.round || {};
  $("inviteBtn").hidden = Boolean(run);
  if (run) setText($("menuRoom"), run.official ? t("Daily challenge. Leaving ends your attempt with the points you have.") : t("A run on a shared court. It does not change any leaderboard."));
  else setText($("menuRoom"), t(official(wanted.room) ? "Public match: {mode}" : "Private room {code}", { mode: t(modeNames[wanted.mode]), code: wanted.room }));
  $("volumeInput").value = getVolume();
  $("effectsInput").checked = renderer.effects;
  openDialog("menuDialog");
}

function changeVolume(value) {
  unlock();
  setVolume(value);
  $("volumeInput").value = value;
}

$("menuBtn").addEventListener("click", openMenu);
$("leaveBtn").addEventListener("click", () => { $("menuDialog").close(); leave(); });
$("spectatorLeave").addEventListener("click", leave);
$("spectatorJoin").addEventListener("click", () => { wanted.spectate = false; unlock(); connection.send(joinMessage()); });
$("spectatorNext").addEventListener("click", () => {
  const players = match?.standings || [];
  if (players.length) watching = players[(players.findIndex((player) => player.id === watching) + 1) % players.length].id;
});
$("inviteBtn").addEventListener("click", async () => { $("menuDialog").close(); toast(await shareLink(roomLink(wanted.room))); });
const share = async () => toast(await shareResult(lastResult, lastResult.link));
$("shareBtn").addEventListener("click", () => {
  if (lastResult?.link) share();
  else connection.send({ type: "share" });
});
$("replayBtn").addEventListener("click", () => connection.send({ type: "replay" }));
$("volumeInput").addEventListener("input", (event) => changeVolume(Number(event.target.value)));
$("effectsInput").addEventListener("change", (event) => {
  renderer.effects = event.target.checked;
  local.setItem("vix.effects", event.target.checked ? "on" : "off");
});
renderer.effects = local.getItem("vix.effects") !== "off";
document.addEventListener("vix:open", (event) => { lobby.renderProfile(); openDialog(event.detail); });

$("fullscreenBtn").hidden = !document.fullscreenEnabled;
$("fullscreenBtn").addEventListener("click", () => {
  (document.fullscreenElement ? document.exitFullscreen() : document.documentElement.requestFullscreen()).catch(() => {});
});
document.addEventListener("fullscreenchange", () => setText($("fullscreenBtn"), t(document.fullscreenElement ? "Exit fullscreen" : "Fullscreen")));

let installPrompt = null;
addEventListener("beforeinstallprompt", (event) => { event.preventDefault(); installPrompt = event; $("installBtn").hidden = false; });
$("installBtn").addEventListener("click", async () => { await installPrompt?.prompt(); installPrompt = null; $("installBtn").hidden = true; });

new ResizeObserver(() => renderer.resize()).observe($("arena"));
document.fonts?.ready.then(() => lobby.renderLook());
requestAnimationFrame(frame);

// A reload in the middle of a match goes straight back to it.
const previous = readJson(session, activeKey);
if (!redirecting && typeof previous?.room === "string" && performance.getEntriesByType("navigation")[0]?.type === "reload") enter(previous);
else session.removeItem(activeKey);

// Registered late: its downloads must not compete with the first page load.
if ("serviceWorker" in navigator) setTimeout(() => navigator.serviceWorker.register("/sw.js").catch(() => {}), 3000);
