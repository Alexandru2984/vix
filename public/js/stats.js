import { $, el } from "./dom.js";
import { modeNames } from "./hud.js";
import { formatNumber } from "./i18n.js";

let period = "all";

async function get(path) {
  const response = await fetch(path);
  if (!response.ok) throw new Error(`${path}: ${response.status}`);
  return response.json();
}

function uptime(seconds) {
  if (seconds < 3600) return `${Math.floor(seconds / 60)} min`;
  return seconds < 172_800 ? `${Math.floor(seconds / 3600)} h` : `${Math.floor(seconds / 86_400)} days`;
}

const emptyRow = (columns, text) => el("tr", {}, el("td", { colspan: columns, text }));

async function refresh() {
  const requested = period;
  try {
    const [stats, board, history] = await Promise.all([get("/api/stats"), get(`/api/leaderboard?period=${requested}`), get("/api/matches")]);
    if (requested !== period) return;
    $("figures").replaceChildren(...[
      ["People playing", formatNumber(stats.humanPlayers)],
      ["Watching", formatNumber(stats.spectators)],
      ["Rounds since restart", formatNumber(stats.totalRoundsCompletedSinceStart)],
      ["Balls collected", formatNumber(stats.totalOrbPickupsSinceStart)],
      ["Simulation time, p95", `${(stats.tickDurationUs.p95 / 1000).toFixed(1)} ms`],
      ["Running for", uptime(stats.uptimeSeconds)]
    ].map(([label, value]) => el("div", {}, el("dt", { text: label }), el("dd", { text: value }))));
    $("boardRows").replaceChildren(...(board.entries.length ? board.entries.map((entry) => el("tr", {},
      el("td", { text: entry.rank }), el("th", { scope: "row", text: entry.name }), el("td", { text: formatNumber(entry.wins) }),
      el("td", { text: formatNumber(entry.rounds) }), el("td", { text: formatNumber(Math.round(entry.averageScore)) }), el("td", { text: formatNumber(entry.bestScore) })))
      : [emptyRow(6, "No finished rounds in this period yet.")]));
    $("matchRows").replaceChildren(...(history.matches.length ? history.matches.map((match) => el("tr", {},
      el("td", { text: (modeNames[match.mode] || "Rush") + (match.private ? ", private" : "") }), el("th", { scope: "row", text: match.winner.name }),
      el("td", { text: formatNumber(match.winner.score) }), el("td", { text: match.participants.filter((participant) => !participant.bot).length }),
      el("td", { text: new Date(match.endedAt).toLocaleString(undefined, { dateStyle: "medium", timeStyle: "short" }) })))
      : [emptyRow(5, "No rounds have been recorded yet.")]));
    $("statsError").hidden = true;
  } catch {
    $("statsError").hidden = false;
  }
}

for (const button of document.querySelectorAll("[data-period]")) {
  button.addEventListener("click", () => {
    ({ period } = button.dataset);
    for (const other of document.querySelectorAll("[data-period]")) other.setAttribute("aria-pressed", String(other === button));
    refresh();
  });
}
refresh();
setInterval(() => { if (!document.hidden) refresh(); }, 15_000);
