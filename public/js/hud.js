import { $, el, setText } from "./dom.js";
import { formatNumber, formatTime, ordinal, t } from "./i18n.js";
import { drawMinimap } from "./render.js";
import { local, readJson } from "./storage.js";

export const modeNames = { rush: "Rush", crown: "Crown", teams: "Teams" };
export const eventNames = { ice: "Ice", gold: "Gold", turbo: "Turbo" };
export const eventRules = {
  ice: "Weekend: frozen court, you slide",
  gold: "Weekend: golden stars everywhere",
  turbo: "Weekend: your dash recharges twice as fast"
};
export const eventSummaries = { ice: "a frozen court", gold: "golden stars everywhere", turbo: "a dash that is ready twice as fast" };
export const teamNames = ["Coral", "Sky"];
export const emotes = [["hi", "Hi!"], ["gg", "GG"], ["nice", "Nice!"], ["oops", "Oops"], ["help", "Help!"], ["catch", "Catch me!"]];
const awardNames = { collector: "Most balls", thief: "Most steals", crown: "Longest reign", zone: "Zone keeper" };
const abilityNames = ["dash", "shield", "magnet"];

export class Hud {
  constructor({ onAbility, onEmote, onChat, onVote }) {
    this.muted = new Set(readJson(local, "vix.muted.v1") || []);
    this.unread = 0;
    this.onVote = onVote;
    this.rows = Array.from({ length: 6 }, () => {
      const row = { rank: el("i"), swatch: el("span", { class: "swatch" }), name: el("b"), score: el("em") };
      row.element = el("li", {}, row.rank, row.swatch, row.name, row.score);
      row.element.hidden = true;
      $("standings").append(row.element);
      return row;
    });
    for (const name of abilityNames) {
      const button = $(`${name}Btn`);
      // Touch should react on contact, not on release.
      button.addEventListener("pointerdown", (event) => { if (event.pointerType !== "mouse") { event.preventDefault(); onAbility(name); } });
      button.addEventListener("click", (event) => { if (event.pointerType === "mouse" || event.detail === 0) onAbility(name); });
    }
    emotes.forEach(([id, label], index) => $("emotes").append(el("button", { type: "button", onclick: () => { onEmote(index); this.toggleEmotes(false); } }, t(label))));
    $("emoteBtn").addEventListener("click", () => this.toggleEmotes());
    $("chatBtn").addEventListener("click", () => this.toggleChat());
    $("resultsHide").addEventListener("click", () => { $("results").hidden = true; });
    $("chatForm").addEventListener("submit", (event) => {
      event.preventDefault();
      const text = $("chatInput").value.trim();
      $("chatInput").value = "";
      if (text) onChat(text);
      else this.toggleChat(false);
    });
    $("chatInput").addEventListener("keydown", (event) => { if (event.key === "Escape") this.toggleChat(false); });
  }

  reset() {
    for (const id of ["feed", "chatLog", "voteOptions"]) $(id).replaceChildren();
    for (const id of ["results", "coach", "connection", "emotes"]) $(id).hidden = true;
    this.toggleChat(false);
    this.toggleEmotes(false);
    this.announce("");
    this.votes = null;
  }

  toggleEmotes(open = $("emotes").hidden) {
    $("emotes").hidden = !open;
    $("emoteBtn").setAttribute("aria-expanded", String(open));
  }

  get chatOpen() { return $("chat").classList.contains("open"); }
  toggleChat(open = !this.chatOpen) {
    $("chat").classList.toggle("open", open);
    document.body.classList.toggle("chatting", open);
    $("chatBtn").setAttribute("aria-expanded", String(open));
    if (open) {
      this.unread = 0;
      $("chatBadge").hidden = true;
      $("chatInput").focus({ preventScroll: true });
      $("chatLog").scrollTop = $("chatLog").scrollHeight;
    } else if (document.activeElement === $("chatInput")) $("chatInput").blur();
  }

  announce(text, tone = "", ms = 2600) {
    const banner = $("banner");
    clearTimeout(this.bannerTimer);
    setText(banner, text);
    banner.dataset.tone = tone;
    banner.classList.toggle("shown", Boolean(text));
    if (text) this.bannerTimer = setTimeout(() => banner.classList.remove("shown"), ms);
  }

  coach(text) {
    $("coach").hidden = !text;
    if (text) setText($("coach"), text);
  }

  note(...content) {
    const feed = $("feed");
    const line = el("li", {}, ...content);
    feed.append(line);
    while (feed.children.length > 4) feed.firstElementChild.remove();
    setTimeout(() => line.remove(), 7000);
  }

  addChat(from, text, live = true) {
    if (this.muted.has(from)) return;
    const log = $("chatLog");
    const author = el("button", { type: "button", title: t("Tap a name to mute or unmute"), text: from, onclick: () => this.toggleMute(from) });
    log.append(el("li", {}, author, ` ${text}`));
    while (log.children.length > 60) log.firstElementChild.remove();
    log.scrollTop = log.scrollHeight;
    if (!live || this.chatOpen) return;
    this.note(el("b", { text: from }), ` ${text}`);
    this.unread++;
    $("chatBadge").hidden = false;
    setText($("chatBadge"), Math.min(this.unread, 9));
  }

  toggleMute(name) {
    const muted = !this.muted.delete(name);
    if (muted) this.muted.add(name);
    local.setItem("vix.muted.v1", JSON.stringify([...this.muted].slice(-100)));
    $("chatLog").append(el("li", { class: "system", text: t(muted ? "Muted {name}" : "Unmuted {name}", { name }) }));
  }

  update(match) {
    const { round } = match.state;
    const { me } = match;
    const players = match.standings;
    setText($("clock"), formatTime(round.secondsRemaining));
    $("scoreboard").classList.toggle("urgent", round.phase === "active" && round.secondsRemaining <= 10);
    $("scoreboard").classList.toggle("frenzy", Boolean(round.frenzy));
    // The round that has just ended keeps its label until the next one starts.
    const run = (round.phase === "intermission" && match.state.results?.run) || round.run;
    const target = run?.target;
    // On a shared court only the own score counts, also in a team round.
    const teams = target ? null : round.teams;
    const extra = round.event ? t(eventNames[round.event]) : run?.day ? t(run.official ? "Daily" : "Practice") : "";
    setText($("modeLabel"), [t(modeNames[round.mode]), extra].filter(Boolean).join(" · "));
    $("scoreboard").classList.toggle("teams", Boolean(teams));
    if (teams) {
      for (const [index, side] of ["left", "right"].entries()) {
        setText($(`${side}Value`), formatNumber(teams[index]));
        setText($(`${side}Label`), t(teamNames[index]) + (me?.team === index ? ` · ${t("you")}` : ""));
      }
    } else {
      const rank = players.findIndex((player) => player.id === match.id) + 1;
      setText($("leftValue"), me ? formatNumber(me.score) : "–");
      setText($("leftLabel"), t("points"));
      setText($("rightValue"), target ? formatNumber(target.score) : rank ? ordinal(rank) : "–");
      setText($("rightLabel"), target ? t("to beat") : t("of {n}", { n: players.length }));
    }
    $("scoreboard").classList.toggle("beaten", Boolean(target && me?.score > target.score));

    const shown = players.slice(0, 5);
    if (me && !shown.includes(me)) shown.push(me);
    this.rows.forEach((row, index) => {
      const player = shown[index];
      row.element.hidden = !player;
      if (!player) return;
      setText(row.rank, players.indexOf(player) + 1);
      setText(row.name, player.name);
      setText(row.score, formatNumber(player.score));
      row.swatch.style.backgroundColor = player.color;
      row.element.classList.toggle("me", player.id === match.id);
      row.element.classList.toggle("bot", player.bot);
      row.element.classList.toggle("crowned", match.state.crown?.holder === player.id);
    });

    for (const name of abilityNames) {
      const button = $(`${name}Btn`);
      const left = me?.abilities[`${name}CooldownMs`] || 0;
      const share = Math.min(1, left / match.cooldown(name)).toFixed(2);
      if (button.dataset.share !== share) {
        button.dataset.share = share;
        button.style.setProperty("--cool", share);
      }
      // Not part of the check above: the last few milliseconds round to zero too.
      button.classList.toggle("ready", left === 0);
      button.classList.toggle("active", Boolean(me?.abilities[`${name}Ms`]));
    }
    if (round.phase === "intermission") this.updateVote(match);
  }

  minimap(view) { drawMinimap($("minimap"), view); }

  updateVote(match) {
    const { round } = match.state;
    const options = Object.keys(round.votes || {});
    if (this.votes !== round.id && options.length) {
      this.votes = round.id;
      $("voteOptions").replaceChildren(...options.map((id) => {
        const map = match.maps.get(id);
        const preview = el("canvas", { width: 200, height: 120, "aria-hidden": "true" });
        drawMinimap(preview, { map });
        return el("button", { type: "button", "data-map": id, "aria-pressed": "false", disabled: match.spectator, onclick: () => {
          for (const button of $("voteOptions").children) button.setAttribute("aria-pressed", String(button.dataset.map === id));
          this.onVote(id);
        } }, preview, el("b", { text: t(map.name) }), el("span"));
      }));
    }
    for (const button of $("voteOptions").children) setText(button.lastElementChild, t("{n} votes", { n: round.votes[button.dataset.map] || 0 }));
    setText($("voteTitle"), round.run ? t("Next round in {n} s", { n: round.secondsRemaining }) : `${t("Vote for the next court")} · ${round.secondsRemaining} s`);
  }

  showResults(match, summary) {
    const { results, round } = match.state;
    if (!results) return;
    const { standings, awards, run } = results;
    const mine = standings.find((row) => row.id === match.id);
    const winner = round.lastWinner;
    let title = t("It’s a draw");
    if (mine?.winner) title = t(winner.team === undefined ? "You win!" : "Your team wins!");
    else if (winner.team !== undefined || winner.id) title = t("{name} wins", { name: winner.team === undefined ? winner.name : t(winner.name) });
    const beaten = Boolean(mine && run?.target && mine.score > run.target.score);
    if (mine && run?.target) {
      const { name } = run.target;
      if (name === mine.name) title = t(beaten ? "You beat your own score!" : "Your best still stands");
      else title = beaten ? t("You beat {name}!", { name }) : t("{name} is still ahead", { name });
    }
    setText($("resultsTitle"), title);
    $("results").classList.toggle("won", run?.target ? beaten : Boolean(mine?.winner));

    const ranked = mine && run?.rank;
    const you = ranked ? [t("{n} points: {rank} of {total} today", { n: formatNumber(mine.score), rank: ordinal(run.rank), total: formatNumber(run.players) })]
      : mine ? [t("You finished {rank} with {n} points", { rank: ordinal(standings.indexOf(mine) + 1), n: formatNumber(mine.score) })] : [];
    if (summary) {
      you.push(t("+{n} XP", { n: summary.xp }));
      if (summary.newBest) you.push(t("New personal best"));
    }
    setText($("resultsYou"), you.join(" · "));

    const top = standings.slice(0, 5);
    if (mine && !top.includes(mine)) top.push(mine);
    $("resultsRows").replaceChildren(...top.map((row) => {
      const swatch = el("span", { class: "swatch" });
      swatch.style.backgroundColor = row.color;
      return el("li", { class: `${row === mine ? "me" : ""} ${row.bot ? "bot" : ""}`, value: standings.indexOf(row) + 1 },
        el("i", { text: standings.indexOf(row) + 1 }), swatch, el("b", { text: row.name }), el("em", { text: formatNumber(row.score) }));
    }));
    $("resultsAwards").replaceChildren(...awards.map((award) => el("li", {}, el("span", { text: t(awardNames[award.key]) }), el("b", { text: award.name }), el("em", { text: formatNumber(award.value) }))));
    $("shareBtn").hidden = !mine;
    $("replayBtn").hidden = !run;
    this.toggleChat(false);
    this.toggleEmotes(false);
    $("results").hidden = false;
  }

  hideResults() { $("results").hidden = true; }

  connection(text) {
    $("connection").hidden = !text;
    if (text) setText($("connection"), text);
  }
}
