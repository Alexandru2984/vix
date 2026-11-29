(() => {
  "use strict";
  const storage = window.VixStorage.local;
  const session = window.VixStorage.session;
  const fields = ["best", "points", "rounds", "wins", "abilities"];
  const bounded = (value) => Number.isSafeInteger(value) && value >= 0 ? Math.min(value, 1_000_000_000) : 0;
  let saved;
  try { saved = JSON.parse(storage.getItem("vix.progress.v1") || "{}"); } catch {}
  const progress = Object.fromEntries(fields.map((field) => [field, bounded(saved?.[field])]));
  let ledger;
  try { ledger = JSON.parse(session.getItem("vix.rounds.v1") || "[]"); } catch {}
  const rounds = new Map(Array.isArray(ledger) ? ledger.slice(-32).filter((entry) =>
    Array.isArray(entry) && typeof entry[0] === "string" && entry[1] &&
    typeof entry[1] === "object" && typeof entry[1].active === "boolean" &&
    typeof entry[1].complete === "boolean" && Number.isSafeInteger(entry[1].score)) : []);
  const achievements = [
    { title: "First spark", text: "Reach 25 points in a round", key: "best", goal: 25 },
    { title: "Triple digits", text: "Reach 100 points in a round", key: "best", goal: 100 },
    { title: "Orb enthusiast", text: "Gain 500 points across your games", key: "points", goal: 500 },
    { title: "See it through", text: "Finish your first round", key: "rounds", goal: 1 },
    { title: "Arena champion", text: "Win a round", key: "wins", goal: 1 },
    { title: "Full toolkit", text: "Use 10 abilities", key: "abilities", goal: 10 }
  ];
  const unlocked = new Set(achievements.filter((item) => progress[item.key] >= item.goal).map((item) => item.title));
  let saveTimer = 0;
  let toastTimer = 0;
  let dirty = false;
  function flush() {
    clearTimeout(saveTimer);
    saveTimer = 0;
    if (!dirty) return;
    fields.forEach((field) => { progress[field] = bounded(progress[field]); });
    storage.setItem("vix.progress.v1", JSON.stringify(progress));
    session.setItem("vix.rounds.v1", JSON.stringify([...rounds].slice(-32)));
    dirty = false;
  }
  function toast(message) {
    const element = document.getElementById("experienceToast");
    element.textContent = message;
    element.classList.remove("hidden");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => element.classList.add("hidden"), 4500);
  }
  function render() {
    document.querySelectorAll("[data-progress]").forEach((element) => {
      element.textContent = progress[element.dataset.progress].toLocaleString();
    });
    const list = document.getElementById("achievementList");
    list.replaceChildren();
    for (const item of achievements) {
      const earned = progress[item.key] >= item.goal;
      const row = document.createElement("li");
      row.className = earned ? "achievement earned" : "achievement";
      const title = document.createElement("strong");
      title.textContent = item.title;
      const text = document.createElement("span");
      text.textContent = item.text;
      const status = document.createElement("em");
      status.textContent = earned ? "Unlocked" : `${Math.min(progress[item.key], item.goal)} / ${item.goal}`;
      row.append(title, text, status);
      list.append(row);
      if (earned && !unlocked.has(item.title)) {
        unlocked.add(item.title);
        toast(`Achievement unlocked: ${item.title}`);
      }
    }
  }
  function changed() {
    dirty = true;
    if (!saveTimer) saveTimer = setTimeout(flush, 750);
    render();
  }
  window.VixExperience = {
    observe(player, room, round) {
      if (!player || player.bot || !round?.id) return;
      const key = `${room}:${round.id}:${player.id}`;
      const score = bounded(player.score);
      let entry = rounds.get(key);
      let updated = false;
      if (!entry) {
        entry = { score, active: round.phase === "active", complete: false };
        rounds.set(key, entry);
        if (rounds.size > 32) rounds.delete(rounds.keys().next().value);
        updated = true;
      }
      if (score > progress.best) { progress.best = score; updated = true; }
      if (score > entry.score && !entry.complete) { progress.points += score - entry.score; updated = true; }
      if (entry.score !== score) { entry.score = score; updated = true; }
      if (round.phase === "intermission" && entry.active && !entry.complete) {
        entry.complete = true;
        progress.rounds += 1;
        if (round.lastWinner?.id === player.id) progress.wins += 1;
        updated = true;
      }
      if (updated) changed();
    },
    ability() { progress.abilities += 1; changed(); },
    toast,
    flush
  };
  function openDialog(id) {
    const dialog = document.getElementById(id);
    if (!dialog.open) {
      document.dispatchEvent(new Event("vix:overlay"));
      dialog.showModal();
    }
  }
  for (const id of ["guideBtn", "settingsGuideBtn"]) {
    document.getElementById(id).addEventListener("click", () => openDialog("guideDialog"));
  }
  for (const id of ["lobbyProgressBtn", "settingsProgressBtn"]) {
    document.getElementById(id).addEventListener("click", () => openDialog("progressDialog"));
  }
  document.querySelectorAll("[data-close-dialog]").forEach((button) => {
    button.addEventListener("click", () => button.closest("dialog").close());
  });
  document.querySelectorAll(".arena-dialog").forEach((dialog) => {
    dialog.addEventListener("click", (event) => {
      if (event.target === dialog) {
        const rect = dialog.getBoundingClientRect();
        if (event.clientX < rect.left || event.clientX > rect.right || event.clientY < rect.top || event.clientY > rect.bottom) dialog.close();
      }
    });
  });
  const fullscreen = document.getElementById("fullscreenBtn");
  fullscreen.hidden = !document.fullscreenEnabled;
  fullscreen.addEventListener("click", async () => {
    try {
      if (document.fullscreenElement) await document.exitFullscreen();
      else await document.documentElement.requestFullscreen();
    } catch { toast("Fullscreen is unavailable in this browser."); }
  });
  document.addEventListener("fullscreenchange", () => {
    fullscreen.textContent = document.fullscreenElement ? "Exit fullscreen" : "Fullscreen";
  });
  window.addEventListener("pagehide", flush);
  document.addEventListener("visibilitychange", () => { if (document.hidden) flush(); });
  render();
})();
