// Personal progress. It lives in this browser only and is deliberately
// separate from the server leaderboard, which is computed from real matches.
import { local, readJson, session } from "./storage.js";
import { skins } from "./theme.js";

const profileKey = "vix.profile.v2";
const counters = ["xp", "best", "points", "rounds", "wins", "orbs", "steals", "crown", "zone", "teams", "combo", "challenges", "streak"];
const bounded = (value) => (Number.isSafeInteger(value) && value >= 0 ? Math.min(value, 1_000_000_000) : 0);

export const skinLevels = { plain: 1, ring: 1, split: 2, stripes: 3, star: 4, bolt: 5, target: 7, fox: 10 };

export const achievements = [
  { id: "first", title: "First whistle", text: "Finish a round", key: "rounds", goal: 1 },
  { id: "win", title: "Winner", text: "Win a round", key: "wins", goal: 1 },
  { id: "hundred", title: "Triple digits", text: "Score 100 in one round", key: "best", goal: 100 },
  { id: "threehundred", title: "On fire", text: "Score 300 in one round", key: "best", goal: 300 },
  { id: "combo", title: "Unbroken", text: "Reach a ×8 combo", key: "combo", goal: 8 },
  { id: "thief", title: "Pickpocket", text: "Steal from rivals 25 times", key: "steals", goal: 25 },
  { id: "royal", title: "Heavy head", text: "Earn 200 points with the crown", key: "crown", goal: 200 },
  { id: "zone", title: "Holding ground", text: "Earn 200 points in the zone", key: "zone", goal: 200 },
  { id: "team", title: "Team player", text: "Finish 5 team rounds", key: "teams", goal: 5 },
  { id: "collector", title: "Ball machine", text: "Collect 500 balls", key: "orbs", goal: 500 },
  { id: "streak", title: "Regular", text: "Play 3 days in a row", key: "streak", goal: 3 },
  { id: "tenwins", title: "Court legend", text: "Win 10 rounds", key: "wins", goal: 10 }
];

const challengePool = [
  { id: "orbs", goal: 40, text: "Collect {n} balls" },
  { id: "wins", goal: 1, text: "Win a round" },
  { id: "steals", goal: 6, text: "Steal from rivals {n} times" },
  { id: "rounds", goal: 3, text: "Finish {n} rounds" },
  { id: "best", goal: 150, text: "Score {n} in one round", peak: true },
  { id: "crown", goal: 40, text: "Earn {n} points with the crown" },
  { id: "zone", goal: 30, text: "Earn {n} points in the zone" },
  { id: "teams", goal: 1, text: "Finish a team round" },
  { id: "combo", goal: 6, text: "Reach a ×{n} combo", peak: true }
];
export const challengeXp = 75;

export const dayKey = (date = new Date()) => `${date.getFullYear()}-${String(date.getMonth() + 1).padStart(2, "0")}-${String(date.getDate()).padStart(2, "0")}`;

// Everyone gets the same three challenges on the same calendar day.
export function challengesFor(day) {
  let hash = 2166136261;
  for (const character of day) hash = Math.imul(hash ^ character.charCodeAt(0), 16777619) >>> 0;
  const pool = [...challengePool];
  return Array.from({ length: 3 }, () => {
    hash = (Math.imul(hash, 1664525) + 1013904223) >>> 0;
    return pool.splice(Math.floor((hash / 4294967296) * pool.length), 1)[0];
  });
}

const xpForLevel = (level) => 60 * level * (level - 1);
export function levelFor(xp) {
  let level = 1;
  while (xp >= xpForLevel(level + 1)) level++;
  return { level, into: xp - xpForLevel(level), needed: xpForLevel(level + 1) - xpForLevel(level) };
}

function load() {
  const saved = readJson(local, profileKey);
  const profile = Object.fromEntries(counters.map((key) => [key, bounded(saved?.[key])]));
  profile.lastDay = typeof saved?.lastDay === "string" ? saved.lastDay : "";
  profile.daily = saved?.daily && typeof saved.daily === "object" ? saved.daily : {};
  if (!saved) {
    // Carry over what the previous version of the game recorded.
    const old = readJson(local, "vix.progress.v1");
    for (const key of ["best", "points", "rounds", "wins"]) profile[key] = bounded(old?.[key]);
    profile.xp = bounded(Math.floor(profile.points / 2) + profile.rounds * 20 + profile.wins * 50);
  }
  return profile;
}

export class Progress {
  constructor() {
    this.profile = load();
    this.rounds = new Set((readJson(session, "vix.rounds.v2") || []).slice?.(-32));
  }

  get level() { return levelFor(this.profile.xp); }
  skinUnlocked(skin) { return skins.includes(skin) && this.level.level >= skinLevels[skin]; }

  // A streak survives until a full calendar day passes without a round.
  streak(now = new Date()) {
    const yesterday = new Date(now.getFullYear(), now.getMonth(), now.getDate() - 1);
    return [dayKey(now), dayKey(yesterday)].includes(this.profile.lastDay) ? this.profile.streak : 0;
  }

  challenges(now = new Date()) {
    const day = dayKey(now);
    const progress = this.profile.daily.day === day ? this.profile.daily.progress || {} : {};
    return challengesFor(day).map((challenge) => {
      const value = Math.min(bounded(progress[challenge.id]), challenge.goal);
      return { ...challenge, value, done: value >= challenge.goal };
    });
  }

  // Counts a finished round exactly once, also across reconnects and reloads.
  finishRound(key, round, now = new Date()) {
    if (this.rounds.has(key)) return null;
    this.rounds.add(key);
    session.setItem("vix.rounds.v2", JSON.stringify([...this.rounds].slice(-32)));

    const { profile } = this;
    const levelBefore = this.level.level;
    const earnedBefore = new Set(achievements.filter((item) => profile[item.key] >= item.goal).map((item) => item.id));
    const openBefore = new Set(this.challenges(now).filter((challenge) => !challenge.done).map((challenge) => challenge.id));
    const newBest = round.score > profile.best && profile.rounds > 0;

    const totals = { rounds: 1, wins: round.won ? 1 : 0, orbs: round.orbs, steals: round.steals, crown: round.crown, zone: round.zone, teams: round.mode === "teams" ? 1 : 0 };
    for (const [name, amount] of Object.entries(totals)) profile[name] = bounded(profile[name] + bounded(amount));
    profile.points = bounded(profile.points + bounded(round.score));
    profile.best = Math.max(profile.best, bounded(round.score));
    profile.combo = Math.max(profile.combo, bounded(round.combo));

    const day = dayKey(now);
    if (profile.lastDay !== day) {
      profile.streak = this.streak(now) + 1;
      profile.lastDay = day;
    }
    if (profile.daily.day !== day) profile.daily = { day, progress: {} };
    const today = profile.daily.progress;
    const peaks = { best: round.score, combo: round.combo };
    for (const challenge of challengesFor(day)) {
      today[challenge.id] = challenge.peak
        ? Math.max(bounded(today[challenge.id]), bounded(peaks[challenge.id]))
        : bounded(bounded(today[challenge.id]) + bounded(totals[challenge.id]));
    }
    const completed = this.challenges(now).filter((challenge) => challenge.done && openBefore.has(challenge.id));
    profile.challenges = bounded(profile.challenges + completed.length);

    const xp = 20 + Math.floor(bounded(round.score) / 2) + (round.won ? 50 : 0) + completed.length * challengeXp;
    profile.xp = bounded(profile.xp + xp);
    local.setItem(profileKey, JSON.stringify(profile));
    const { level } = this.level;
    return {
      xp, completed, newBest,
      levelUp: level > levelBefore ? level : null,
      unlockedSkins: skins.filter((skin) => skinLevels[skin] > levelBefore && skinLevels[skin] <= level),
      earned: achievements.filter((item) => profile[item.key] >= item.goal && !earnedBefore.has(item.id))
    };
  }
}
