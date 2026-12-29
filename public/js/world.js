// Pure game state helpers shared by the live match, the lobby scene and tests.

const collections = { players: "removedPlayers", orbs: "removedOrbs", powerups: "removedPowerups", hazards: "removedHazards", events: "removedEvents" };
const singles = ["controlZone", "crown", "round", "results"];

export function stateFromSnapshot(snapshot) {
  const state = { snapshotId: snapshot.snapshotId };
  for (const key of Object.keys(collections)) state[key] = new Map((snapshot[key] || []).map((item) => [item.id, item]));
  for (const key of singles) state[key] = snapshot[key] ?? null;
  return state;
}

// Returns false when the delta does not follow the current state.
export function applyDelta(state, delta) {
  if (!state || delta.baseSnapshotId !== state.snapshotId) return false;
  for (const [key, removedKey] of Object.entries(collections)) {
    for (const id of delta[removedKey] || []) state[key].delete(id);
    for (const item of delta[key] || []) state[key].set(item.id, item);
  }
  for (const key of singles) if (key in delta) state[key] = delta[key];
  state.snapshotId = delta.snapshotId;
  return true;
}

export function collides(map, x, y, radius) {
  if (x < radius || y < radius || x > map.width - radius || y > map.height - radius) return true;
  return map.obstacles.some((o) => {
    const dx = x - Math.min(Math.max(x, o.x), o.x + o.w);
    const dy = y - Math.min(Math.max(y, o.y), o.y + o.h);
    return dx * dx + dy * dy < radius * radius;
  });
}

const clamp = (value, low, high) => Math.min(Math.max(value, low), high);

// Mirrors the server: each axis moves on its own and stops at obstacles.
// `grip` is only set on ice, where the velocity follows the input slowly.
export function movePlayer(position, input, seconds, map, { speed, radius, phasing, grip }) {
  const length = Math.hypot(input.x, input.y);
  const scale = (length > 1 ? 1 / length : 1) * speed;
  const share = grip ? 1 - Math.exp(-grip * seconds) : 1;
  const { vx = 0, vy = 0 } = position;
  position.vx = vx + (input.x * scale - vx) * share;
  position.vy = vy + (input.y * scale - vy) * share;
  const aimed = { x: position.x + position.vx * seconds, y: position.y + position.vy * seconds };
  const x = clamp(aimed.x, radius, map.width - radius);
  if (phasing || !collides(map, x, position.y, radius)) position.x = x;
  const y = clamp(aimed.y, radius, map.height - radius);
  if (phasing || !collides(map, position.x, y, radius)) position.y = y;
  if (position.x !== aimed.x) position.vx = 0;
  if (position.y !== aimed.y) position.vy = 0;
  return position;
}

// Mirrors the server: eight steps that end at the first obstacle.
export function dashPlayer(position, direction, map, { radius, phasing, dashDistance }) {
  for (let i = 0; i < 8; i++) {
    const x = clamp(position.x + (direction.x * dashDistance) / 8, radius, map.width - radius);
    const y = clamp(position.y + (direction.y * dashDistance) / 8, radius, map.height - radius);
    if (!phasing && collides(map, x, y, radius)) break;
    position.x = x;
    position.y = y;
  }
  return position;
}

export function standings(players) {
  return [...players].sort((a, b) => b.score - a.score || a.name.localeCompare(b.name));
}

// Position on a track of timed samples. Large jumps (respawns) do not glide.
export function sampleTrack(track, time) {
  if (time <= track[0].t) return track[0];
  for (let i = track.length - 1; i > 0; i--) {
    const from = track[i - 1];
    const to = track[i];
    if (time < from.t) continue;
    if (time >= to.t || Math.hypot(to.x - from.x, to.y - from.y) > 300) return to;
    const progress = (time - from.t) / (to.t - from.t);
    return { x: from.x + (to.x - from.x) * progress, y: from.y + (to.y - from.y) * progress };
  }
  return track.at(-1);
}
