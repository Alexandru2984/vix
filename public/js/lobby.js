import { $, el, setText } from "./dom.js";
import { eventSummaries } from "./hud.js";
import { formatNumber, lang, t } from "./i18n.js";
import { achievements, skinLevels } from "./progress.js";
import { local, session } from "./storage.js";
import { colors, puckSprite, skins } from "./theme.js";

export const officialRooms = { rush: "public", crown: "public-crown", teams: "public-teams" };
const officialMode = (room) => Object.keys(officialRooms).find((mode) => officialRooms[mode] === room);

export function sanitizeRoom(value) {
  return String(value || "").toLowerCase().replace(/[^a-z0-9_-]+/g, "-").replace(/^-+|-+$/g, "").slice(0, 24);
}

// Forty random bits without look-alike characters: easy to read aloud and
// hopeless to guess at the rate the server accepts joins.
export function newRoomCode() {
  const alphabet = "abcdefghjkmnpqrstuvwxyz23456789".padEnd(32, "0");
  const letters = [...crypto.getRandomValues(new Uint8Array(8))].map((byte) => alphabet[byte % 32]).join("");
  return `${letters.slice(0, 4)}-${letters.slice(4)}`;
}

export function roomLink(room) {
  const link = new URL(location.pathname, location.origin);
  if (room && room !== "public") link.searchParams.set("room", room);
  return link.href;
}

export class Lobby {
  constructor({ progress, onPlay }) {
    this.progress = progress;
    this.onPlay = onPlay;
    this.invite = null;
    const savedColor = Number(local.getItem("vix.color") ?? NaN);
    this.color = Number.isInteger(savedColor) && savedColor >= 0 && savedColor < colors.length ? savedColor : Math.floor(Math.random() * (colors.length - 2));
    // Kept from the first visit, so that nobody has to pick it to keep it.
    local.setItem("vix.color", this.color);
    const savedSkin = local.getItem("vix.skin");
    this.skin = progress.skinUnlocked(savedSkin) ? savedSkin : "plain";

    $("nameInput").value = local.getItem("vix.name") || "";
    const savedMode = local.getItem("vix.mode");
    if (officialRooms[savedMode]) this.selectMode(savedMode);
    this.readLocation();

    $("playPanel").addEventListener("submit", (event) => { event.preventDefault(); this.play(false); });
    $("watchBtn").addEventListener("click", () => this.play(true));
    $("friendsBtn").addEventListener("click", () => {
      this.remember();
      onPlay({ room: newRoomCode(), mode: this.mode, invited: true });
    });
    $("inviteCancel").addEventListener("click", () => this.setInvite(null));
    for (const button of document.querySelectorAll("[data-period]")) button.addEventListener("click", () => this.loadBoard(button.dataset.period));
    for (const id of ["lookBtn", "profileBtn"]) $(id).addEventListener("click", () => document.dispatchEvent(new CustomEvent("vix:open", { detail: "profileDialog" })));

    this.buildPickers();
    this.renderProfile();
    this.loadBoard("week");
    this.active = true;
    this.refreshRooms();
    setInterval(() => { if (this.active && !document.hidden) this.refreshRooms(); }, 10_000);
  }

  get mode() { return new FormData($("playPanel")).get("mode") || "rush"; }
  get name() { return $("nameInput").value.trim(); }
  selectMode(mode) { $("playPanel").elements.mode.value = mode; }

  readLocation() {
    const room = sanitizeRoom(new URLSearchParams(location.search).get("room"));
    const mode = officialMode(room);
    if (mode) this.selectMode(mode);
    this.setInvite(room && !mode ? room : null);
  }

  setInvite(room) {
    this.invite = room;
    $("inviteNote").hidden = !room;
    $("modePicker").hidden = Boolean(room);
    setText($("inviteCode"), room || "");
    setText($("playBtn"), t(room ? "Join room" : "Play"));
    if (!room && location.search) history.replaceState(null, "", location.pathname);
  }

  remember() {
    local.setItem("vix.name", this.name);
    local.setItem("vix.mode", this.mode);
  }

  play(spectate) {
    this.remember();
    this.onPlay({ room: this.invite || officialRooms[this.mode], mode: this.mode, spectate });
  }

  busy(text) {
    for (const id of ["playBtn", "friendsBtn", "watchBtn"]) $(id).disabled = Boolean(text);
    setText($("playBtn"), text || t(this.invite ? "Join room" : "Play"));
  }

  error(message) {
    $("joinError").hidden = !message;
    setText($("joinError"), message || "");
  }

  async refreshRooms() {
    try {
      const response = await fetch("/api/rooms");
      if (!response.ok) return;
      const { rooms, event } = await response.json();
      for (const room of rooms) {
        const label = room.code && document.querySelector(`[data-online="${CSS.escape(room.code)}"]`);
        if (label) setText(label, room.humans ? t("{n} online", { n: room.humans }) : t("vs bots"));
      }
      $("eventNote").hidden = !event;
      $("eventNote").classList.toggle("active", Boolean(event?.active));
      if (event) setText($("eventNote"), t(event.active ? "This weekend: {rule}" : "From Saturday: {rule}", { rule: t(eventSummaries[event.id]) }));
    } catch { /* counts are optional */ }
  }

  async loadBoard(period) {
    this.period = period;
    for (const button of document.querySelectorAll("[data-period]")) button.setAttribute("aria-pressed", String(button.dataset.period === period));
    let entries = null;
    try {
      const response = await fetch(`/api/leaderboard?period=${period}`);
      if (response.ok) ({ entries } = await response.json());
    } catch { /* reported below */ }
    if (this.period !== period) return;
    $("boardRows").replaceChildren(...(entries || []).map((entry) => el("tr", {},
      el("td", { text: entry.rank }), el("th", { scope: "row", text: entry.name }),
      el("td", { text: formatNumber(entry.wins) }), el("td", { text: formatNumber(entry.rounds) }), el("td", { text: formatNumber(entry.bestScore) }))));
    $("boardEmpty").hidden = Boolean(entries?.length);
    setText($("boardEmpty"), t(entries ? "No finished rounds yet. The first one could be yours." : "The leaderboard is not available right now."));
  }

  buildPickers() {
    const radio = (group, value, label, content, checked, onpick) => {
      const input = el("input", { type: "radio", name: group, value, "aria-label": label });
      input.checked = checked;
      input.addEventListener("change", () => { onpick(); this.renderLook(); });
      return el("label", {}, input, content);
    };
    $("colorPicker").replaceChildren(...colors.map((color, index) => {
      const dot = el("span", { class: "swatch" });
      dot.style.backgroundColor = color;
      return radio("color", index, t("Colour {n}", { n: index + 1 }), dot, index === this.color, () => { this.color = index; local.setItem("vix.color", index); });
    }));
    this.skinInputs = new Map(skins.map((skin) => {
      const canvas = el("canvas", { width: 96, height: 104, "aria-hidden": "true" });
      const note = el("small");
      const label = radio("skin", skin, t(skin), canvas, skin === this.skin, () => { this.skin = skin; local.setItem("vix.skin", skin); });
      label.append(note);
      return [skin, { label, canvas, note, input: label.querySelector("input") }];
    }));
    $("skinPicker").replaceChildren(...[...this.skinInputs.values()].map(({ label }) => label));
  }

  renderLook() {
    const paint = (canvas, skin) => {
      const context = canvas.getContext("2d");
      const sprite = puckSprite(colors[this.color], skin, Math.floor(canvas.width / 2 - 6));
      context.clearRect(0, 0, canvas.width, canvas.height);
      context.drawImage(sprite, (canvas.width - sprite.width) / 2, 0);
    };
    paint($("lookPreview"), this.skin);
    for (const [skin, { canvas }] of this.skinInputs) paint(canvas, skin);
  }

  renderProfile() {
    const { progress } = this;
    const { level, into, needed } = progress.level;
    const streak = progress.streak();
    const headline = streak > 1 ? t("Level {level}, {streak}-day streak", { level, streak }) : t("Level {n}", { n: level });
    const detail = t("{into} of {needed} XP to level {next}", { into, needed, next: level + 1 });
    setText($("profileTitle"), headline);
    setText($("profileLine"), `${headline}. ${detail}.`);
    setText($("xpText"), detail);
    $("xpBar").setAttribute("aria-label", detail);
    $("xpBar").firstElementChild.style.width = `${Math.round((into / needed) * 100)}%`;
    $("challengeList").replaceChildren(...progress.challenges().map((challenge) => {
      const bar = el("i");
      bar.style.width = `${Math.round((challenge.value / challenge.goal) * 100)}%`;
      return el("li", { class: challenge.done ? "done" : "" }, el("b", { text: t(challenge.text, { n: challenge.goal }) }),
        el("span", { text: challenge.done ? t("Done") : t("{value} of {goal}", challenge) }), el("div", { class: "meter" }, bar));
    }));
    $("achievementList").replaceChildren(...achievements.map((item) => {
      const value = Math.min(progress.profile[item.key], item.goal);
      const earned = value >= item.goal;
      return el("li", { class: earned ? "earned" : "" }, el("b", { text: t(item.title) }), el("span", { text: t(item.text) }),
        el("em", { text: earned ? t("Done") : t("{value} of {goal}", { value: formatNumber(value), goal: formatNumber(item.goal) }) }));
    }));
    for (const [skin, { input, note }] of this.skinInputs) {
      const unlocked = progress.skinUnlocked(skin);
      input.disabled = !unlocked;
      setText(note, unlocked ? t(skin) : t("Unlocks at level {n}", { n: skinLevels[skin] }));
    }
    this.renderLook();
  }

  // Romanian visitors get the Romanian page once; an explicit choice sticks.
  static redirectToLanguage() {
    $("languageLink").addEventListener("click", (event) => {
      event.preventDefault();
      local.setItem("vix.language", lang === "ro" ? "en" : "ro");
      location.assign((lang === "ro" ? "/" : "/ro") + location.search);
    });
    if (lang === "en" && !local.getItem("vix.language") && !session.getItem("vix.active") && navigator.language?.startsWith("ro")) {
      local.setItem("vix.language", "ro");
      location.replace(`/ro${location.search}`);
      return true;
    }
    return false;
  }
}
