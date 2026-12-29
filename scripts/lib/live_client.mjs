// A protocol client that keeps the state of its match, for live tests.
import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { next } from "./test_server.mjs";

const collections = { players: "removedPlayers", orbs: "removedOrbs", powerups: "removedPowerups", hazards: "removedHazards", events: "removedEvents" };
let nextAddress = 1;

export class LiveClient {
  static async join(server, { address = `198.51.100.${nextAddress++}`, ...options } = {}) {
    const client = new LiveClient();
    client.state = {};
    client.events = new Map();
    client.log = [];
    client.rounds = [];
    client.ws = await server.open(address);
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
    if (message.type === "snapshot") {
      this.first ??= structuredClone(message);
      this.state = message;
    }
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
