// Today's challenge in the lobby: the court, the board and the own result.
import { $, el, setText } from "./dom.js";
import { modeNames } from "./hud.js";
import { formatNumber, ordinal, t } from "./i18n.js";
import { local, readJson } from "./storage.js";

const ownKey = "vix.daily";
const refreshMs = 60_000;

export class Daily {
  constructor({ onPlay, isVisible }) {
    this.today = null;
    for (const id of ["dailyBtn", "dailyPlay"]) $(id).addEventListener("click", onPlay);
    this.load();
    setInterval(() => { if (isVisible()) this.load(); }, refreshMs);
  }

  // The own attempt of the day on display. `id` and `score` may be missing.
  get own() {
    const own = readJson(local, ownKey);
    return own && own.day === this.today?.day ? own : null;
  }

  finished(result) {
    const own = readJson(local, ownKey);
    if (own?.day === result.day && result.score === undefined) return;
    local.setItem(ownKey, JSON.stringify(result));
    this.render();
  }

  async load() {
    const { day, id } = readJson(local, ownKey) || {};
    try {
      const response = await fetch(`/api/daily${day && id ? `?score=${encodeURIComponent(id)}` : ""}`);
      this.today = response.ok ? await response.json() : null;
    } catch {
      this.today = null;
    }
    this.render();
  }

  render() {
    const { today, own } = this;
    const court = today ? `${t(modeNames[today.mode])} · ${t(today.mapName)}` : "";
    setText($("dailyBrief"), own ? t("Practise today’s court") : t("Your first round counts"));
    setText($("dailyPlay"), own ? t("Practise today’s court") : t("Play today’s challenge"));
    setText($("dailyCourt"), court);
    const minutes = Math.ceil((today?.secondsRemaining || 0) / 60);
    setText($("dailyNext"), today ? t("Next one in {h} h {m} min", { h: Math.floor(minutes / 60), m: minutes % 60 }) : "");

    const entries = today?.entries || [];
    $("dailyRows").replaceChildren(...entries.map((entry) => el("li", { class: today.you?.rank === entry.rank ? "me" : "" },
      el("i", { text: entry.rank }), el("b", { text: entry.name }), el("em", { text: formatNumber(entry.score) }))));
    $("dailyEmpty").hidden = Boolean(entries.length);
    setText($("dailyEmpty"), t(today ? "Nobody has finished today’s challenge yet. The first place is free." : "The board is not available right now."));

    const you = today?.you ? t("You: {rank} of {total} with {n} points", { rank: ordinal(today.you.rank), total: formatNumber(today.players), n: formatNumber(today.you.score) })
      : own?.score !== undefined && own ? t("Your score today: {n}", { n: formatNumber(own.score) }) : "";
    $("dailyYou").hidden = !you;
    setText($("dailyYou"), you);
    $("dailyYesterday").hidden = !today?.yesterday;
    if (today?.yesterday) setText($("dailyYesterday"), t("Yesterday’s best: {name}, {n} points", { name: today.yesterday.name, n: formatNumber(today.yesterday.score) }));
  }
}
