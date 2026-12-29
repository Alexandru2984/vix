import { t } from "./i18n.js";
import { ball, crownPath, ink, puckSprite, shade, starPath, teamColors, themeFor } from "./theme.js";

const TAU = Math.PI * 2;
const blockHeight = 16;
const styleNames = { collector: "Collector", thief: "Thief", guardian: "Guardian", hunter: "Hunter" };
const font = (weight, size) => `${weight} ${size}px Archivo, "Arial Narrow", Arial, sans-serif`;
const clamp = (value, low, high) => Math.min(Math.max(value, low), high);

function seeded(seed) {
  let value = seed;
  return () => {
    value = (value * 1664525 + 1013904223) % 4294967296;
    return value / 4294967296;
  };
}

function roundRect(context, x, y, w, h, r) {
  context.beginPath();
  context.moveTo(x + r, y);
  context.arcTo(x + w, y, x + w, y + h, r);
  context.arcTo(x + w, y + h, x, y + h, r);
  context.arcTo(x, y + h, x, y, r);
  context.arcTo(x, y, x + w, y, r);
  context.closePath();
}

// Everything that never moves, painted once per map and zoom level.
function paintCourt(map, scale, event) {
  const canvas = document.createElement("canvas");
  canvas.width = Math.ceil(map.width * scale);
  canvas.height = Math.ceil(map.height * scale);
  const context = canvas.getContext("2d", { alpha: false });
  const theme = themeFor(map.id);
  const { width: w, height: h } = map;
  context.scale(scale, scale);
  context.fillStyle = theme.court;
  context.fillRect(0, 0, w, h);

  const [accent, tint] = theme.paint;
  context.fillStyle = tint;
  for (const x of [0, w]) {
    context.beginPath();
    context.arc(x, h / 2, 430, 0, TAU);
    context.fill();
  }
  context.fillStyle = accent;
  for (const [x, turn] of [[24, 0], [w - 24, Math.PI]]) {
    context.beginPath();
    context.arc(x, h / 2, 170, turn - Math.PI / 2, turn + Math.PI / 2);
    context.fill();
  }

  // Scuffs keep large flat areas from looking synthetic.
  const random = seeded(map.id.length * 7919 + 11);
  for (let i = 0; i < 1400; i++) {
    context.fillStyle = random() > 0.5 ? "rgba(255,255,255,0.09)" : "rgba(10,6,40,0.09)";
    context.beginPath();
    context.ellipse(random() * w, random() * h, 1 + random() * 5, 1 + random() * 2, random() * TAU, 0, TAU);
    context.fill();
  }

  context.strokeStyle = "rgba(255,255,255,0.92)";
  context.lineWidth = 8;
  context.strokeRect(24, 24, w - 48, h - 48);
  context.beginPath();
  context.moveTo(w / 2, 24);
  context.lineTo(w / 2, h - 24);
  context.moveTo(w / 2 + 150, h / 2);
  context.arc(w / 2, h / 2, 150, 0, TAU);
  for (const [x, turn] of [[24, 0], [w - 24, Math.PI]]) {
    context.moveTo(x, h / 2 - 430);
    context.arc(x, h / 2, 430, turn - Math.PI / 2, turn + Math.PI / 2);
    const depth = turn ? -300 : 300;
    context.moveTo(x, h / 2 - 170);
    context.lineTo(x + depth, h / 2 - 170);
    context.lineTo(x + depth, h / 2 + 170);
    context.lineTo(x, h / 2 + 170);
  }
  context.stroke();

  if (event === "ice") {
    context.fillStyle = "rgba(190,242,255,0.7)";
    context.fillRect(0, 0, w, h);
    context.strokeStyle = "rgba(255,255,255,0.7)";
    context.lineWidth = 2.5;
    for (let i = 0; i < 150; i++) {
      const turn = random() * TAU;
      context.beginPath();
      context.arc(random() * w, random() * h, 60 + random() * 240, turn, turn + 0.25 + random() * 0.6);
      context.stroke();
    }
  }

  for (const [i, o] of map.obstacles.entries()) {
    context.fillStyle = "rgba(10,6,40,0.28)";
    roundRect(context, o.x + 6, o.y + 10, o.w + 6, o.h + 8, 12);
    context.fill();
    context.fillStyle = theme.side;
    roundRect(context, o.x, o.y - blockHeight, o.w, o.h + blockHeight, 10);
    context.fill();
    const container = map.id === "harbor" ? [theme.block, "#ff5a4e", "#f4f4f0", "#2b3ff2"][i % 4] : theme.block;
    context.fillStyle = container;
    roundRect(context, o.x, o.y - blockHeight, o.w, o.h, 10);
    context.fill();
    context.save();
    context.clip();
    context.strokeStyle = shade(container, -0.16);
    context.lineWidth = 5;
    context.beginPath();
    if (map.id === "harbor") {
      const along = o.w >= o.h;
      for (let d = 14; d < (along ? o.w : o.h); d += 18) {
        if (along) { context.moveTo(o.x + d, o.y - blockHeight); context.lineTo(o.x + d, o.y + o.h); }
        else { context.moveTo(o.x, o.y - blockHeight + d); context.lineTo(o.x + o.w, o.y - blockHeight + d); }
      }
    } else if (map.id === "rooftop") {
      const cx = o.x + o.w / 2;
      const cy = o.y - blockHeight + o.h / 2;
      const r = Math.min(o.w, o.h) * 0.32;
      context.moveTo(cx + r, cy);
      context.arc(cx, cy, r, 0, TAU);
      for (let a = 0; a < 6; a++) { context.moveTo(cx, cy); context.lineTo(cx + Math.cos((a * TAU) / 6) * r, cy + Math.sin((a * TAU) / 6) * r); }
    } else if (map.id === "cage") {
      for (let d = -o.h; d < o.w; d += 26) {
        context.moveTo(o.x + d, o.y - blockHeight); context.lineTo(o.x + d + o.h, o.y - blockHeight + o.h);
        context.moveTo(o.x + d + o.h, o.y - blockHeight); context.lineTo(o.x + d, o.y - blockHeight + o.h);
      }
    } else {
      context.rect(o.x + 16, o.y - blockHeight + 16, o.w - 32, o.h - 32);
    }
    context.stroke();
    context.restore();
  }
  return canvas;
}

export class Renderer {
  constructor(canvas) {
    this.canvas = canvas;
    this.context = canvas.getContext("2d", { alpha: false });
    this.effects = true;
    this.reducedMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;
    this.pixelCap = 2;
    this.camera = null;
    this.particles = [];
    this.floaters = [];
    this.trails = new Map();
    this.emotes = new Map();
    this.shake = 0;
    this.court = null;
    this.resize();
  }

  resize() {
    const ratio = Math.min(devicePixelRatio || 1, this.pixelCap);
    this.width = this.canvas.clientWidth || innerWidth;
    this.height = this.canvas.clientHeight || innerHeight;
    this.ratio = ratio;
    this.canvas.width = Math.round(this.width * ratio);
    this.canvas.height = Math.round(this.height * ratio);
    // Equal viewing area on every screen shape keeps phones competitive.
    this.zoom = clamp(Math.sqrt(this.width * this.height) / 900, 0.56, 1.7);
    this.insets = this.width < 700 ? { x: 40, top: 230, bottom: 230 } : this.height < 560 ? { x: 190, top: 80, bottom: 50 } : { x: 110, top: 110, bottom: 130 };
  }

  reset() {
    this.camera = null;
    this.particles = [];
    this.floaters = [];
    this.trails.clear();
    this.emotes.clear();
    this.shake = 0;
  }

  burst(x, y, color, count = 10, speed = 180) {
    if (!this.effects) return;
    const total = this.reducedMotion ? Math.ceil(count / 3) : count;
    for (let i = 0; i < total && this.particles.length < 260; i++) {
      const angle = Math.random() * TAU;
      const velocity = speed * (0.35 + Math.random() * 0.8);
      this.particles.push({ x, y, vx: Math.cos(angle) * velocity, vy: Math.sin(angle) * velocity, life: 1, fade: 1.6 + Math.random(), size: 3 + Math.random() * 5, color });
    }
  }

  float(x, y, text, color = "#ffffff", size = 24) {
    this.floaters.push({ x, y, text, color, size, life: 1 });
    if (this.floaters.length > 24) this.floaters.shift();
  }

  bump(amount) { if (!this.reducedMotion && this.effects) this.shake = Math.max(this.shake, amount); }
  emote(id, text, now) { this.emotes.set(id, { text, until: now + 2200, from: now }); }

  draw(view, focus, now, seconds) {
    const { context, ratio, zoom } = this;
    const { map } = view;
    if (!this.width || !this.height) return;
    const viewW = this.width / zoom;
    const viewH = this.height / zoom;
    // Near the edges the view runs past the court, so that the HUD covers
    // empty ground instead of the player.
    const { x: insetX, top: insetTop, bottom: insetBottom } = this.insets;
    const limit = (value, size, extent, before, after) => {
      const low = size / 2 - before / zoom;
      const high = extent - size / 2 + after / zoom;
      return low > high ? (low + high) / 2 : clamp(value, low, high);
    };
    const goal = { x: limit(focus.x, viewW, map.width, insetX, insetX), y: limit(focus.y, viewH, map.height, insetTop, insetBottom) };
    if (!this.camera || Math.hypot(goal.x - this.camera.x, goal.y - this.camera.y) > 900) this.camera = goal;
    const follow = 1 - Math.exp(-seconds * 14);
    this.camera.x += (goal.x - this.camera.x) * follow;
    this.camera.y += (goal.y - this.camera.y) * follow;
    this.shake *= Math.exp(-seconds * 9);
    const jitter = this.shake > 0.3 ? this.shake : 0;
    const left = this.camera.x - viewW / 2 + (Math.random() - 0.5) * jitter;
    const top = this.camera.y - viewH / 2 + (Math.random() - 0.5) * jitter;
    this.bounds = { left, top, viewW, viewH };

    const theme = themeFor(map.id);
    context.setTransform(ratio, 0, 0, ratio, 0, 0);
    context.fillStyle = theme.out;
    context.fillRect(0, 0, this.width, this.height);
    context.setTransform(ratio * zoom, 0, 0, ratio * zoom, -left * ratio * zoom, -top * ratio * zoom);

    const scale = Math.min(ratio * zoom, 1.5);
    const event = view.round?.event;
    if (this.court?.map !== map || this.court.event !== event || Math.abs(this.court.scale - scale) > 0.01) this.court = { map, event, scale, image: paintCourt(map, scale, event) };
    context.drawImage(this.court.image, 0, 0, map.width, map.height);

    if (view.zone) this.drawZone(view, now);
    for (const hazard of view.hazards) this.drawHazard(hazard, now);
    for (const powerup of view.powerups) this.drawPowerup(powerup, now);
    for (const orb of view.orbs) this.drawOrb(orb, now);
    if (view.crown && !view.crown.holder) this.drawLooseCrown(view.crown, now);
    this.drawTrails(view, seconds);
    const players = view.players.sort((a, b) => a.y - b.y);
    for (const player of players) this.drawPlayer(player, view, now);
    this.drawParticles(seconds);
    for (const player of players) this.drawLabel(player, now);
    this.drawFloaters(seconds);
    if (view.pointers !== false) this.drawPointers(view, focus);
  }

  visible(x, y, reach) {
    const { left, top, viewW, viewH } = this.bounds;
    return x > left - reach && y > top - reach && x < left + viewW + reach && y < top + viewH + reach;
  }

  drawZone({ zone, players }, now) {
    if (!this.visible(zone.x, zone.y, zone.radius + 20)) return;
    const { context } = this;
    const inside = players.filter((player) => Math.hypot(player.x - zone.x, player.y - zone.y) < zone.radius);
    const sides = new Set(inside.map((player) => player.team ?? player.id));
    const fill = sides.size === 1 ? inside[0].color : "#ffffff";
    context.globalAlpha = 0.3;
    context.fillStyle = fill;
    context.beginPath();
    context.arc(zone.x, zone.y, zone.radius, 0, TAU);
    context.fill();
    context.globalAlpha = 1;
    context.lineWidth = 9;
    context.strokeStyle = sides.size > 1 ? "#ffc21a" : "#ffffff";
    context.setLineDash([34, 20]);
    context.lineDashOffset = this.reducedMotion ? 0 : -now / 28;
    context.stroke();
    context.setLineDash([]);
    context.font = font(900, 54);
    context.textAlign = "center";
    context.textBaseline = "middle";
    context.fillStyle = "rgba(255,255,255,0.85)";
    context.fillText(sides.size > 1 ? "×" : `+${zone.pointsPerSecond}`, zone.x, zone.y);
  }

  drawHazard(hazard, now) {
    if (!this.visible(hazard.x, hazard.y, hazard.radius + 20)) return;
    const { context } = this;
    const pulse = this.reducedMotion ? 0 : Math.sin(now / 260 + hazard.x) * 2.5;
    context.save();
    context.beginPath();
    context.arc(hazard.x, hazard.y, hazard.radius + pulse, 0, TAU);
    context.fillStyle = ink;
    context.fill();
    context.clip();
    context.strokeStyle = "#ff2e43";
    context.lineWidth = 13;
    context.beginPath();
    const shift = this.reducedMotion ? 0 : (now / 40) % 32;
    for (let d = -hazard.radius * 2 - 32; d < hazard.radius * 2; d += 32) {
      context.moveTo(hazard.x + d + shift - hazard.radius, hazard.y + hazard.radius);
      context.lineTo(hazard.x + d + shift + hazard.radius, hazard.y - hazard.radius);
    }
    context.stroke();
    context.restore();
    context.lineWidth = 5;
    context.strokeStyle = "#ffffff";
    context.beginPath();
    context.arc(hazard.x, hazard.y, hazard.radius + pulse, 0, TAU);
    context.stroke();
  }

  drawPowerup(powerup, now) {
    const { x } = powerup;
    if (!this.visible(x, powerup.y, 40)) return;
    const { context } = this;
    const y = powerup.y - 6 - (this.reducedMotion ? 0 : Math.sin(now / 320 + x) * 4);
    context.fillStyle = "rgba(10,6,40,0.3)";
    context.beginPath();
    context.ellipse(x, powerup.y + 16, 18, 7, 0, 0, TAU);
    context.fill();
    roundRect(context, x - 20, y - 20, 40, 40, 9);
    context.fillStyle = powerup.color;
    context.fill();
    context.lineWidth = 4;
    context.strokeStyle = "#ffffff";
    context.stroke();
    context.fillStyle = ink;
    context.strokeStyle = ink;
    if (powerup.kind === "double") {
      context.font = font(900, 22);
      context.textAlign = "center";
      context.textBaseline = "middle";
      context.fillText("×2", x, y + 1);
    } else if (powerup.kind === "frost") {
      context.lineWidth = 4;
      context.beginPath();
      for (let i = 0; i < 3; i++) {
        const angle = (i * Math.PI) / 3 + Math.PI / 6;
        context.moveTo(x + Math.cos(angle) * 12, y + Math.sin(angle) * 12);
        context.lineTo(x - Math.cos(angle) * 12, y - Math.sin(angle) * 12);
      }
      context.stroke();
    } else {
      context.beginPath();
      for (const [px, py] of [[4, -14], [-9, 3], [-1, 3], [-4, 14], [9, -3], [1, -3]]) context.lineTo(x + px, y + py);
      context.closePath();
      context.fill();
    }
  }

  drawOrb(orb, now) {
    if (!this.visible(orb.x, orb.y, 50)) return;
    const { context } = this;
    const grow = Math.min(1, orb.age / 180);
    if (orb.golden) {
      const spin = this.reducedMotion ? 0 : now / 900;
      context.fillStyle = "rgba(255,255,255,0.4)";
      starPath(context, orb.x, orb.y, 48 * grow, 26 * grow, 10, spin);
      context.fill();
      context.fillStyle = "#ffb300";
      starPath(context, orb.x, orb.y, 28 * grow, 14 * grow);
      context.fill();
      context.lineWidth = 4;
      context.strokeStyle = "#ffffff";
      context.lineJoin = "round";
      context.stroke();
      return;
    }
    const big = orb.value > 5;
    const radius = (big ? 15 : 11) * grow;
    context.fillStyle = "rgba(10,6,40,0.28)";
    context.beginPath();
    context.ellipse(orb.x + 2, orb.y + radius * 0.8, radius, radius * 0.5, 0, 0, TAU);
    context.fill();
    context.fillStyle = big ? "#ffffff" : ball;
    context.beginPath();
    context.arc(orb.x, orb.y, radius, 0, TAU);
    context.fill();
    context.lineWidth = 2.5;
    context.strokeStyle = big ? "#ff5a4e" : "#7d9a00";
    const lean = (orb.x + orb.y) % 3;
    context.beginPath();
    context.arc(orb.x - radius * 1.25, orb.y, radius, -0.72 + lean * 0.05, 0.72);
    context.moveTo(orb.x + radius * 1.25 + Math.cos(Math.PI - 0.72) * radius, orb.y + Math.sin(Math.PI - 0.72) * radius);
    context.arc(orb.x + radius * 1.25, orb.y, radius, Math.PI - 0.72, Math.PI + 0.72);
    context.stroke();
  }

  drawCrown(x, y, size) {
    const { context } = this;
    crownPath(context, x, y, size);
    context.lineJoin = "round";
    context.lineWidth = size * 0.42;
    context.strokeStyle = ink;
    context.stroke();
    context.fillStyle = "#ffc21a";
    context.fill();
  }

  drawLooseCrown(crown, now) {
    const bob = this.reducedMotion ? 0 : Math.sin(now / 240) * 5;
    const { context } = this;
    context.lineWidth = 5;
    context.strokeStyle = "#ffffff";
    context.beginPath();
    context.arc(crown.x, crown.y, 34 + (this.reducedMotion ? 0 : (now / 30) % 26), 0, TAU);
    context.stroke();
    this.drawCrown(crown.x, crown.y - 6 + bob, 20);
  }

  drawTrails({ players }, seconds) {
    if (!this.effects) return;
    const { context } = this;
    for (const player of players) {
      const trail = this.trails.get(player.id) || [];
      const last = trail.at(-1);
      const jump = last ? Math.hypot(player.x - last.x, player.y - last.y) : 0;
      const fast = Boolean(player.boostMs) || jump > 12;
      if (jump < 260 && (fast || trail.length)) trail.push({ x: player.x, y: player.y, life: fast ? 1 : 0 });
      else if (!last || jump >= 260) { trail.length = 0; trail.push({ x: player.x, y: player.y, life: 0 }); }
      else { last.x = player.x; last.y = player.y; }
      context.lineCap = "round";
      context.strokeStyle = player.color;
      for (let i = 1; i < trail.length; i++) {
        trail[i].life -= seconds * 3.2;
        if (trail[i].life <= 0) continue;
        context.globalAlpha = trail[i].life * 0.5;
        context.lineWidth = 30 * trail[i].life;
        context.beginPath();
        context.moveTo(trail[i - 1].x, trail[i - 1].y);
        context.lineTo(trail[i].x, trail[i].y);
        context.stroke();
      }
      while (trail.length > 1 && trail[1].life <= 0) trail.shift();
      this.trails.set(player.id, trail);
    }
    context.globalAlpha = 1;
    if (this.trails.size > players.length * 2 + 8) {
      const alive = new Set(players.map((player) => player.id));
      for (const id of this.trails.keys()) if (!alive.has(id)) this.trails.delete(id);
    }
  }

  drawPlayer(player, { crown, magnetRadius }, now) {
    const { x, y } = player;
    if (!this.visible(x, y, 60)) return;
    const { context } = this;
    const scale = this.ratio * this.zoom;
    const radius = 24;
    const { abilities } = player;
    if (abilities.magnetMs && this.visible(x, y, 0)) {
      const phase = this.reducedMotion ? 0.7 : 1 - ((now / 700) % 1);
      context.lineWidth = 4;
      context.strokeStyle = player.color;
      for (const ring of [phase, (phase + 0.5) % 1]) {
        context.globalAlpha = 0.55 * (1 - ring) + 0.1;
        context.beginPath();
        context.arc(x, y, 30 + ring * (magnetRadius - 30), 0, TAU);
        context.stroke();
      }
      context.globalAlpha = 1;
    }
    context.fillStyle = "rgba(10,6,40,0.32)";
    context.beginPath();
    context.ellipse(x + 3, y + 13, radius, radius * 0.72, 0, 0, TAU);
    context.fill();
    if (player.me) {
      context.lineWidth = 4;
      context.strokeStyle = "#ffffff";
      context.setLineDash([10, 7]);
      context.beginPath();
      context.arc(x, y, radius + 9, 0, TAU);
      context.stroke();
      context.setLineDash([]);
    }
    const sprite = puckSprite(player.color, player.skin, Math.round(radius * scale));
    const lift = 5;
    context.globalAlpha = abilities.shieldMs ? 0.72 : 1;
    context.drawImage(sprite, x - sprite.anchor / scale, y - lift - sprite.anchor / scale, sprite.width / scale, sprite.height / scale);
    context.globalAlpha = 1;
    if (player.slowMs) {
      context.fillStyle = "rgba(143,233,255,0.6)";
      context.beginPath();
      context.arc(x, y - lift, radius, 0, TAU);
      context.fill();
    }
    if (abilities.shieldMs) {
      const ending = abilities.shieldMs < 800 && Math.floor(now / 110) % 2;
      context.lineWidth = 6;
      context.strokeStyle = ending ? "rgba(255,255,255,0.25)" : "#ffffff";
      context.beginPath();
      context.arc(x, y - lift, radius + 7, 0, TAU);
      context.stroke();
    }
    if (crown?.holder === player.id) this.drawCrown(x, y - radius - 13, 14);
    if (player.doubleMs) {
      context.fillStyle = "#ff6ec7";
      context.beginPath();
      context.arc(x + 23, y - 25, 13, 0, TAU);
      context.fill();
      context.fillStyle = ink;
      context.font = font(900, 14);
      context.textAlign = "center";
      context.textBaseline = "middle";
      context.fillText("×2", x + 23, y - 24);
    }
  }

  outlined(text, x, y, fill, width) {
    const { context } = this;
    context.lineJoin = "round";
    context.lineWidth = width;
    context.strokeStyle = ink;
    context.strokeText(text, x, y);
    context.fillStyle = fill;
    context.fillText(text, x, y);
  }

  drawLabel(player, now) {
    if (!this.visible(player.x, player.y, 80)) return;
    const { context } = this;
    const size = clamp(15 / this.zoom, 15, 21);
    context.textAlign = "center";
    context.textBaseline = "alphabetic";
    context.font = font(player.me ? 800 : 650, size);
    if (player.name) this.outlined(player.name, player.x, player.y + 34 + size * 0.8, player.team !== undefined ? shade(teamColors[player.team], 0.55) : "#ffffff", 5);
    if (styleNames[player.style]) {
      context.font = font(600, size * 0.8);
      this.outlined(t(styleNames[player.style]), player.x, player.y + 34 + size * 1.7, "#cfcbe6", 4);
    }
    const emote = this.emotes.get(player.id);
    if (!emote) return;
    if (now > emote.until) { this.emotes.delete(player.id); return; }
    const pop = this.reducedMotion ? 1 : Math.min(1, (now - emote.from) / 120);
    context.save();
    context.translate(player.x, player.y - 58);
    context.scale(pop, pop);
    context.font = font(800, size + 4);
    const width = context.measureText(emote.text).width + 26;
    context.fillStyle = "#ffffff";
    roundRect(context, -width / 2, -20, width, 34, 12);
    context.fill();
    context.beginPath();
    context.moveTo(-7, 13);
    context.lineTo(0, 24);
    context.lineTo(9, 13);
    context.fill();
    context.fillStyle = ink;
    context.textBaseline = "middle";
    context.fillText(emote.text, 0, -2);
    context.restore();
  }

  drawParticles(seconds) {
    const { context } = this;
    for (const particle of this.particles) {
      particle.life -= seconds * particle.fade;
      if (particle.life <= 0) continue;
      const drag = Math.exp(-seconds * 4);
      particle.vx *= drag;
      particle.vy *= drag;
      particle.x += particle.vx * seconds;
      particle.y += particle.vy * seconds;
      context.globalAlpha = Math.min(1, particle.life * 1.6);
      context.fillStyle = particle.color;
      const size = particle.size * (0.5 + particle.life * 0.5);
      context.fillRect(particle.x - size / 2, particle.y - size / 2, size, size);
    }
    context.globalAlpha = 1;
    this.particles = this.particles.filter((particle) => particle.life > 0);
  }

  drawFloaters(seconds) {
    const { context } = this;
    context.textAlign = "center";
    context.textBaseline = "middle";
    for (const floater of this.floaters) {
      floater.life -= seconds * 1.1;
      if (floater.life <= 0) continue;
      floater.y -= seconds * (this.reducedMotion ? 10 : 52);
      context.globalAlpha = Math.min(1, floater.life * 2.2);
      context.font = font(900, floater.size / Math.min(1, this.zoom));
      this.outlined(floater.text, floater.x, floater.y, floater.color, 7);
    }
    context.globalAlpha = 1;
    this.floaters = this.floaters.filter((floater) => floater.life > 0);
  }

  // Arrows at the screen edge towards things worth chasing out of view.
  drawPointers(view, focus) {
    const targets = [];
    const golden = view.orbs.find((orb) => orb.golden);
    if (golden) targets.push({ ...golden, fill: "#ffb300" });
    if (view.zone) targets.push({ x: view.zone.x, y: view.zone.y, fill: "#ffffff" });
    if (view.crown) {
      const holder = view.players.find((player) => player.id === view.crown.holder);
      if (!holder?.me) targets.push({ x: holder?.x ?? view.crown.x, y: holder?.y ?? view.crown.y, fill: "#ffc21a", crown: true });
    }
    const { context } = this;
    const { left, top, viewW, viewH } = this.bounds;
    const insetX = 46 / this.zoom;
    const insetY = 110 / this.zoom;
    for (const target of targets) {
      if (target.x === undefined || this.visible(target.x, target.y, -20)) continue;
      const dx = target.x - focus.x;
      const dy = target.y - focus.y;
      const reach = Math.min(
        dx > 0 ? (left + viewW - insetX - focus.x) / dx : dx < 0 ? (left + insetX - focus.x) / dx : Infinity,
        dy > 0 ? (top + viewH - insetY - focus.y) / dy : dy < 0 ? (top + insetY - focus.y) / dy : Infinity);
      if (!(reach > 0 && reach < 1)) continue;
      context.save();
      context.translate(focus.x + dx * reach, focus.y + dy * reach);
      const size = 1 / this.zoom;
      context.scale(size, size);
      if (target.crown) this.drawCrown(0, -20, 9);
      context.rotate(Math.atan2(dy, dx));
      context.beginPath();
      context.moveTo(20, 0);
      context.lineTo(-9, 14);
      context.lineTo(-3, 0);
      context.lineTo(-9, -14);
      context.closePath();
      context.lineWidth = 6;
      context.lineJoin = "round";
      context.strokeStyle = ink;
      context.stroke();
      context.fillStyle = target.fill;
      context.fill();
      context.restore();
    }
  }
}

export function drawMinimap(canvas, view) {
  const context = canvas.getContext("2d");
  const { map } = view;
  const scale = canvas.width / map.width;
  const theme = themeFor(map.id);
  context.setTransform(scale, 0, 0, scale, 0, 0);
  context.fillStyle = theme.court;
  context.fillRect(0, 0, map.width, map.height);
  context.fillStyle = theme.block;
  for (const o of map.obstacles) context.fillRect(o.x, o.y, o.w, o.h);
  if (view.zone) {
    context.lineWidth = 22;
    context.strokeStyle = "#ffffff";
    context.beginPath();
    context.arc(view.zone.x, view.zone.y, view.zone.radius, 0, TAU);
    context.stroke();
  }
  context.fillStyle = ink;
  for (const hazard of view.hazards || []) { context.beginPath(); context.arc(hazard.x, hazard.y, hazard.radius, 0, TAU); context.fill(); }
  for (const orb of view.orbs || []) {
    if (!orb.golden) continue;
    context.fillStyle = "#ffb300";
    starPath(context, orb.x, orb.y, 80, 38);
    context.fill();
  }
  if (view.crown && !view.crown.holder) { context.fillStyle = "#ffc21a"; crownPath(context, view.crown.x, view.crown.y, 55); context.fill(); }
  for (const player of view.players || []) {
    context.fillStyle = "#ffffff";
    context.beginPath();
    context.arc(player.x, player.y, player.me ? 62 : 46, 0, TAU);
    context.fill();
    context.fillStyle = player.color;
    context.beginPath();
    context.arc(player.x, player.y, player.me ? 42 : 32, 0, TAU);
    context.fill();
    if (view.crown?.holder === player.id) { context.fillStyle = "#ffc21a"; crownPath(context, player.x, player.y - 80, 48); context.fill(); }
  }
}
