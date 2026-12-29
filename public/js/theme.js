// Court paint. Each map owns a flat palette; obstacles always contrast with
// their court, and players carry a white rim so any colour reads on any court.
export const ink = "#17142b";
export const ball = "#dcff3c";

export const themes = {
  center: { court: "#2b3ff2", out: "#1a27b8", paint: ["#ff8fd0", "#4a5cff"], block: "#ff5a4e", side: "#b4322b" },
  cage: { court: "#ff7352", out: "#c43f2c", paint: ["#ffc21a", "#ff927a"], block: "#2a2150", side: "#120d28" },
  harbor: { court: "#0c9a8f", out: "#07655f", paint: ["#ffffff", "#2ab8ac"], block: "#ffc21a", side: "#b97f00" },
  rooftop: { court: "#6d47f0", out: "#4223b0", paint: ["#ff8fd0", "#8664ff"], block: "#f1ecff", side: "#a196cf" }
};
export const themeFor = (id) => themes[id] || themes.center;

export const colors = ["#ff5a4e", "#ff9f1c", "#ffd93b", "#37d67a", "#19c9c0", "#4aa8ff", "#8f6bff", "#ff6ec7", "#f4f4f0", "#2a2140"];
export const teamColors = ["#ff5a4e", "#4aa8ff"];

export function shade(hex, amount) {
  const value = Number.parseInt(hex.slice(1), 16);
  const target = amount < 0 ? 0 : 255;
  const mix = (channel) => Math.round(channel + (target - channel) * Math.abs(amount));
  return `rgb(${mix(value >> 16)}, ${mix((value >> 8) & 255)}, ${mix(value & 255)})`;
}

const TAU = Math.PI * 2;

function polygon(context, points) {
  context.beginPath();
  points.forEach(([x, y], i) => (i ? context.lineTo(x, y) : context.moveTo(x, y)));
  context.closePath();
}

export function starPath(context, x, y, outer, inner, points = 5, turn = 0) {
  context.beginPath();
  for (let i = 0; i < points * 2; i++) {
    const radius = i % 2 ? inner : outer;
    const angle = turn - Math.PI / 2 + (i * Math.PI) / points;
    context.lineTo(x + Math.cos(angle) * radius, y + Math.sin(angle) * radius);
  }
  context.closePath();
}

// Artwork on top of a puck of radius `r` centred on the origin.
const skinArt = {
  plain() {},
  ring(context, r, accent) {
    context.lineWidth = r * 0.2;
    context.strokeStyle = accent;
    context.beginPath();
    context.arc(0, 0, r * 0.5, 0, TAU);
    context.stroke();
  },
  split(context, r, accent) {
    context.fillStyle = accent;
    context.beginPath();
    context.arc(0, 0, r, -Math.PI / 4, (Math.PI * 3) / 4);
    context.fill();
  },
  stripes(context, r, accent) {
    context.fillStyle = accent;
    context.save();
    context.rotate(-Math.PI / 5);
    for (const offset of [-0.62, -0.12, 0.38]) context.fillRect(-r, offset * r, r * 2, r * 0.25);
    context.restore();
  },
  star(context, r, accent) {
    context.fillStyle = accent;
    starPath(context, 0, r * 0.04, r * 0.72, r * 0.32);
    context.fill();
  },
  bolt(context, r, accent) {
    context.fillStyle = accent;
    polygon(context, [[0.18, -0.78], [-0.46, 0.12], [-0.06, 0.12], [-0.2, 0.78], [0.46, -0.14], [0.06, -0.14]].map(([x, y]) => [x * r, y * r]));
    context.fill();
  },
  fox(context, r, accent) {
    context.fillStyle = accent;
    polygon(context, [[-0.66, -0.62], [-0.2, -0.3], [0.2, -0.3], [0.66, -0.62], [0.6, 0.1], [0, 0.72], [-0.6, 0.1]].map(([x, y]) => [x * r, y * r]));
    context.fill();
    context.fillStyle = ink;
    for (const x of [-0.26, 0.26]) { context.beginPath(); context.arc(x * r, 0.04 * r, r * 0.1, 0, TAU); context.fill(); }
    context.beginPath();
    context.arc(0, 0.56 * r, r * 0.13, 0, TAU);
    context.fill();
  },
  target(context, r, accent) {
    for (const [size, fill] of [[0.74, accent], [0.48, null], [0.22, accent]]) {
      context.fillStyle = fill || context.canvas.dataset?.color || ink;
      context.beginPath();
      context.arc(0, 0, size * r, 0, TAU);
      context.fill();
    }
  }
};
export const skins = Object.keys(skinArt);

const sprites = new Map();

// A puck seen slightly from the south: side wall, face, artwork, white rim.
export function puckSprite(color, skin, radius) {
  const key = `${color}|${skin}|${radius}`;
  let sprite = sprites.get(key);
  if (sprite) return sprite;
  sprite = document.createElement("canvas");
  const lift = radius * 0.3;
  const size = Math.ceil(radius * 2 + 6);
  sprite.width = size;
  sprite.height = Math.ceil(size + lift);
  sprite.dataset.color = color;
  const context = sprite.getContext("2d");
  const center = size / 2;
  context.translate(center, center);
  context.fillStyle = shade(color, -0.45);
  context.beginPath();
  context.arc(0, lift, radius, 0, Math.PI);
  context.lineTo(-radius, 0);
  context.arc(0, 0, radius, Math.PI, TAU);
  context.fill();
  context.save();
  context.beginPath();
  context.arc(0, 0, radius, 0, TAU);
  context.clip();
  context.fillStyle = color;
  context.fillRect(-radius, -radius, radius * 2, radius * 2);
  const light = Number.parseInt(color.slice(1, 3), 16) * 0.3 + Number.parseInt(color.slice(3, 5), 16) * 0.59 + Number.parseInt(color.slice(5, 7), 16) * 0.11;
  (skinArt[skin] || skinArt.plain)(context, radius * 0.92, light > 165 ? ink : "#ffffff");
  context.restore();
  context.lineWidth = Math.max(1.5, radius * 0.14);
  context.strokeStyle = "#ffffff";
  context.beginPath();
  context.arc(0, 0, radius - context.lineWidth / 2, 0, TAU);
  context.stroke();
  sprite.anchor = center;
  if (sprites.size > 160) sprites.clear();
  sprites.set(key, sprite);
  return sprite;
}

export function crownPath(context, x, y, size) {
  polygon(context, [[-1, 0.55], [-1.1, -0.45], [-0.5, 0.02], [0, -0.75], [0.5, 0.02], [1.1, -0.45], [1, 0.55]].map(([px, py]) => [x + px * size, y + py * size]));
}
