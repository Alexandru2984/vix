// Every sound is synthesised, so there is nothing to download.
import { local } from "./storage.js";

let context = null;
let master = null;
let volume = Math.min(1, Math.max(0, Number(local.getItem("vix.volume") ?? 0.6))) || 0;

export const getVolume = () => volume;
export function setVolume(value) {
  volume = value;
  local.setItem("vix.volume", String(value));
  if (master) master.gain.value = value * 0.5;
}

// Browsers only allow audio after a gesture; call this from one.
export function unlock() {
  const AudioContext = globalThis.AudioContext || globalThis.webkitAudioContext;
  if (!AudioContext) return;
  if (!context) {
    try { context = new AudioContext(); } catch { return; }
    master = context.createGain();
    master.gain.value = volume * 0.5;
    master.connect(context.destination);
  }
  if (context.state === "suspended") context.resume().catch(() => {});
}

function envelope(gain, start, length) {
  const node = context.createGain();
  node.gain.setValueAtTime(0.0001, start);
  node.gain.exponentialRampToValueAtTime(gain, start + 0.008);
  node.gain.exponentialRampToValueAtTime(0.0001, start + length);
  node.connect(master);
  return node;
}

function tone(from, to, length, { type = "triangle", gain = 0.3, delay = 0 } = {}) {
  const start = context.currentTime + delay;
  const oscillator = context.createOscillator();
  oscillator.type = type;
  oscillator.frequency.setValueAtTime(from, start);
  oscillator.frequency.exponentialRampToValueAtTime(to, start + length);
  oscillator.connect(envelope(gain, start, length));
  oscillator.start(start);
  oscillator.stop(start + length + 0.02);
}

function noise(length, frequency, gain) {
  const buffer = context.createBuffer(1, Math.ceil(context.sampleRate * length), context.sampleRate);
  const data = buffer.getChannelData(0);
  for (let i = 0; i < data.length; i++) data[i] = Math.random() * 2 - 1;
  const source = context.createBufferSource();
  source.buffer = buffer;
  const filter = context.createBiquadFilter();
  filter.type = "bandpass";
  filter.frequency.setValueAtTime(frequency, context.currentTime);
  filter.frequency.exponentialRampToValueAtTime(frequency / 3, context.currentTime + length);
  source.connect(filter).connect(envelope(gain, context.currentTime, length));
  source.start();
}

const scale = [0, 2, 4, 7, 9, 12, 14, 16];
const note = (step) => 440 * 2 ** (step / 12);
const arpeggio = (steps, gap = 0.08, options = {}) => steps.forEach((step, i) => tone(note(step), note(step), 0.22, { delay: i * gap, ...options }));

const sounds = {
  orb: (combo = 1) => tone(note(scale[Math.min(combo - 1, scale.length - 1)]), note(scale[Math.min(combo - 1, scale.length - 1)] + 5), 0.11, { gain: 0.22 }),
  golden: () => arpeggio([7, 12, 16, 19], 0.06),
  quest: () => arpeggio([4, 9, 12], 0.07),
  powerup: () => arpeggio([0, 7, 12], 0.05, { type: "square", gain: 0.08 }),
  dash: () => noise(0.18, 2400, 0.5),
  shield: () => tone(220, 520, 0.28, { type: "sine", gain: 0.35 }),
  magnet: () => tone(520, 180, 0.35, { type: "sawtooth", gain: 0.08 }),
  steal: () => { tone(190, 70, 0.16, { type: "square", gain: 0.2 }); arpeggio([12, 16], 0.06); },
  hit: () => { tone(150, 45, 0.24, { type: "square", gain: 0.24 }); noise(0.12, 700, 0.5); },
  hazard: () => tone(130, 95, 0.12, { type: "sawtooth", gain: 0.1 }),
  crown: () => arpeggio([0, 4, 7, 12], 0.07, { type: "square", gain: 0.1 }),
  frost: () => tone(1500, 500, 0.4, { type: "sine", gain: 0.2 }),
  tick: () => tone(880, 880, 0.06, { type: "square", gain: 0.1 }),
  start: () => { tone(440, 440, 0.12); tone(880, 880, 0.35, { delay: 0.16 }); },
  frenzy: () => arpeggio([0, 0, 7], 0.12, { type: "square", gain: 0.12 }),
  win: () => arpeggio([0, 4, 7, 12, 16, 19], 0.1),
  end: () => arpeggio([7, 4, 0], 0.13),
  emote: () => tone(660, 990, 0.09, { type: "sine", gain: 0.18 })
};

export function play(name, ...values) {
  if (!context || context.state !== "running" || volume === 0) return;
  sounds[name](...values);
}
