// One joined (or watched) match: authoritative state from the server, plus
// prediction for the local player and interpolation for everybody else.
import { applyDelta, dashPlayer, movePlayer, sampleTrack, standings, stateFromSnapshot } from "./world.js";

const interpolationDelayMs = 110;
const maxTrack = 12;

export class Match {
  constructor(welcome) {
    this.id = welcome.id || null;
    this.room = welcome.room;
    this.spectator = Boolean(welcome.spectator);
    this.rules = welcome.rules;
    this.maps = new Map(welcome.maps.map((map) => [map.id, map]));
    this.fallbackMap = welcome.world;
    this.state = null;
    this.rtt = 80;
    this.tracks = new Map();
    this.orbViews = new Map();
    this.clockSamples = [];
    this.inputs = [{ at: 0, x: 0, y: 0 }];
    this.lastDash = null;
    this.facing = { x: 1, y: 0 };
    this.predicted = null;
    this.offset = { x: 0, y: 0 };
    this.lastEventId = 0;
  }

  get map() { return this.maps.get(this.state?.round?.map) || this.fallbackMap; }
  get me() { return this.state?.players.get(this.id) || null; }
  get standings() { return this.state ? standings(this.state.players.values()) : []; }

  // Returns what changed, or null when the client must ask for a resync.
  receive(message, now) {
    const previousMe = this.me;
    const previousOrbs = this.state?.orbs ? new Map(this.state.orbs) : new Map();
    const previousRound = this.state?.round;
    const first = !this.state;
    if (message.type === "snapshot") this.state = stateFromSnapshot(message);
    else if (!applyDelta(this.state, message)) return null;

    this.clockSamples.push(now - message.serverTimeMs);
    if (this.clockSamples.length > 60) this.clockSamples.shift();
    this.trackPlayers(message.serverTimeMs);
    this.reconcile(now);

    const events = [...this.state.events.values()].filter((event) => event.id > this.lastEventId).sort((a, b) => a.id - b.id);
    if (events.length) this.lastEventId = events.at(-1).id;
    const { me } = this;
    const { round } = this.state;
    return {
      events: first ? [] : events,
      scoreGain: me && previousMe && previousRound?.id === round.id ? me.score - previousMe.score : 0,
      takenOrbs: previousRound?.id === round.id ? [...previousOrbs.values()].filter((orb) => !this.state.orbs.has(orb.id)) : [],
      roundEnded: !first && previousRound?.phase === "active" && round.phase === "intermission",
      roundStarted: !first && previousRound?.phase === "intermission" && round.phase === "active"
    };
  }

  trackPlayers(time) {
    for (const player of this.state.players.values()) {
      if (player.id === this.id) continue;
      const track = this.tracks.get(player.id) || [];
      if (!track.length || time > track.at(-1).t) track.push({ t: time, x: player.x, y: player.y });
      if (track.length > maxTrack) track.shift();
      this.tracks.set(player.id, track);
    }
    for (const id of this.tracks.keys()) if (!this.state.players.has(id)) this.tracks.delete(id);
  }

  setInput(input, now) {
    const length = Math.hypot(input.x, input.y);
    if (length > 0.05) this.facing = { x: input.x / length, y: input.y / length };
    this.inputs.push({ at: now, x: input.x, y: input.y });
    while (this.inputs.length > 2 && this.inputs[1].at < now - 1500) this.inputs.shift();
  }

  inputAt(time) {
    for (let i = this.inputs.length - 1; i >= 0; i--) if (this.inputs[i].at <= time) return this.inputs[i];
    return this.inputs[0];
  }

  // Length of an ability's cooldown in this round.
  cooldown(ability) {
    return this.rules[ability === "dash" && this.state.round.event === "turbo" ? "turboDashCooldownMs" : `${ability}CooldownMs`];
  }

  movement(me) {
    const { rules, state } = this;
    return {
      radius: rules.playerRadius,
      dashDistance: rules.dashDistance,
      phasing: Boolean(me.abilities.shieldMs),
      grip: state.round.event === "ice" ? rules.iceGrip : 0,
      speed: rules.speed * (me.boostMs ? rules.boostMultiplier : 1) * (me.slowMs ? rules.frostMultiplier : 1) *
        (state.crown?.holder === me.id ? rules.crownMultiplier : 1)
    };
  }

  // Shows our own dash immediately; the replay below keeps it until the
  // cooldown in a snapshot proves that the server has applied it.
  dash(now) {
    const { me } = this;
    if (!me || !this.predicted || me.abilities.dashCooldownMs || this.state.round.phase !== "active") return false;
    if (this.lastDash && now - this.lastDash.at < 600) return false;
    const from = { ...this.predicted };
    this.lastDash = { at: now, ...this.facing };
    dashPlayer(this.predicted, this.facing, this.map, this.movement(me));
    this.offset.x += from.x - this.predicted.x;
    this.offset.y += from.y - this.predicted.y;
    return true;
  }

  // The newest server position reflects our input as of one round trip ago.
  // Replaying the input since then yields where we should be now; whatever is
  // left over is hidden by a short visual blend instead of a jump.
  reconcile(now) {
    const { me } = this;
    if (!me) { this.predicted = null; return; }
    const next = { x: me.x, y: me.y, vx: me.vx, vy: me.vy };
    const movement = this.movement(me);
    const step = 1000 / 60;
    const delay = Math.min(this.rtt, 400) + 25;
    let dash = this.lastDash && !me.abilities.dashCooldownMs && now - this.lastDash.at < delay + 300 ? this.lastDash : null;
    for (let time = now - delay; time < now; time += step) {
      if (dash && dash.at < time + step) {
        dashPlayer(next, dash, this.map, movement);
        dash = null;
      }
      movePlayer(next, this.inputAt(time), Math.min(step, now - time) / 1000, this.map, movement);
    }
    if (dash) dashPlayer(next, dash, this.map, movement);
    if (this.predicted) {
      this.offset.x += this.predicted.x - next.x;
      this.offset.y += this.predicted.y - next.y;
      if (Math.hypot(this.offset.x, this.offset.y) > 320) this.offset = { x: 0, y: 0 };
    }
    this.predicted = next;
  }

  // Advances visuals to `now` and returns positions for drawing.
  frame(now, seconds) {
    const { state } = this;
    if (!state) return null;
    const renderTime = now - Math.min(...this.clockSamples) - interpolationDelayMs;
    const players = [];
    for (const player of state.players.values()) {
      if (player.id === this.id && this.predicted) {
        movePlayer(this.predicted, this.inputAt(now), seconds, this.map, this.movement(player));
        const decay = Math.exp(-seconds / 0.08);
        this.offset.x *= decay;
        this.offset.y *= decay;
        players.push({ ...player, me: true, x: this.predicted.x + this.offset.x, y: this.predicted.y + this.offset.y });
      } else {
        const { x, y } = sampleTrack(this.tracks.get(player.id), renderTime);
        players.push({ ...player, x, y });
      }
    }
    const pull = 1 - Math.exp(-seconds * 16);
    const orbs = [];
    for (const orb of state.orbs.values()) {
      const view = this.orbViews.get(orb.id) || { x: orb.x, y: orb.y, born: now };
      view.x += (orb.x - view.x) * pull;
      view.y += (orb.y - view.y) * pull;
      this.orbViews.set(orb.id, view);
      orbs.push({ ...orb, x: view.x, y: view.y, age: now - view.born });
    }
    for (const id of this.orbViews.keys()) if (!state.orbs.has(id)) this.orbViews.delete(id);
    return {
      map: this.map, players, orbs, powerups: [...state.powerups.values()], hazards: [...state.hazards.values()],
      zone: state.controlZone, crown: state.crown, round: state.round, magnetRadius: this.rules.magnetRadius
    };
  }
}
