// A small local match behind the lobby. It never touches the network beyond
// one request for the court currently played in the public room.
import { ball, colors, skins } from "./theme.js";
import { collides, movePlayer } from "./world.js";

const emptyCourt = { id: "center", width: 2000, height: 1200, obstacles: [] };

export class AttractScene {
  constructor() {
    this.map = emptyCourt;
    this.players = Array.from({ length: 8 }, (_, i) => ({
      id: `demo-${i}`, name: "", color: colors[(i * 3 + 1) % 9], skin: skins[(i * 2 + 1) % skins.length], score: 0, abilities: {}, ...this.spot(), pause: 0
    }));
    this.orbs = Array.from({ length: 20 }, (_, i) => this.orb(i));
    this.nextOrb = this.orbs.length;
    this.loadCourt();
  }

  async loadCourt() {
    try {
      const response = await fetch("/api/state");
      if (!response.ok) return;
      const { world } = await response.json();
      this.map = world;
      for (const item of [...this.players, ...this.orbs]) if (collides(world, item.x, item.y, 30)) Object.assign(item, this.spot());
    } catch { /* the plain court is a fine backdrop */ }
  }

  spot() {
    for (let i = 0; i < 60; i++) {
      const spot = { x: 80 + Math.random() * (this.map.width - 160), y: 80 + Math.random() * (this.map.height - 160) };
      if (!collides(this.map, spot.x, spot.y, 32)) return spot;
    }
    return { x: this.map.width / 2, y: this.map.height / 2 };
  }

  orb(number) { return { id: `demo-orb-${number}`, value: number % 7 ? 5 : 15, color: ball, age: 0, ...this.spot() }; }

  frame(seconds, onCollect) {
    for (const orb of this.orbs) orb.age += seconds * 1000;
    for (const player of this.players) {
      let nearest = this.orbs[0];
      let best = Infinity;
      for (const orb of this.orbs) {
        const distance = Math.hypot(orb.x - player.x, orb.y - player.y);
        if (distance < best) { best = distance; nearest = orb; }
      }
      if (best < 34) {
        onCollect(player, nearest);
        this.orbs[this.orbs.indexOf(nearest)] = this.orb(this.nextOrb++);
        continue;
      }
      const before = { x: player.x, y: player.y };
      const heading = player.pause > 0 ? player.detour : { x: (nearest.x - player.x) / best, y: (nearest.y - player.y) / best };
      player.pause -= seconds;
      movePlayer(player, heading, seconds, this.map, { speed: 215, radius: 24, phasing: false });
      if (player.pause <= 0 && Math.hypot(player.x - before.x, player.y - before.y) < 60 * seconds) {
        const angle = Math.random() * Math.PI * 2;
        player.detour = { x: Math.cos(angle), y: Math.sin(angle) };
        player.pause = 0.5;
      }
    }
    return { map: this.map, players: [...this.players], orbs: this.orbs, powerups: [], hazards: [], zone: null, crown: null, round: null, pointers: false };
  }
}
