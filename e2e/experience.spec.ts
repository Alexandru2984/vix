import { AxeBuilder } from "@axe-core/playwright";
import { expect, test } from "@playwright/test";
import { expectNoHorizontalOverflow, joinArena, saveViewportScreenshot } from "./helpers";

test("lobby and play guide fit the viewport and restore keyboard focus", async ({ page }, testInfo) => {
  await page.goto("/");
  await expect(page.locator("#experienceToast")).toBeHidden();
  await expectNoHorizontalOverflow(page);
  await saveViewportScreenshot(page, testInfo, `lobby-${testInfo.project.name}`);
  await page.locator("#guideBtn").focus();
  await page.keyboard.press("Enter");
  await expect(page.locator("#guideDialog")).toBeVisible();
  const results = await new AxeBuilder({ page }).include("#guideDialog").analyze();
  expect(results.violations).toEqual([]);
  await expectNoHorizontalOverflow(page);
  await saveViewportScreenshot(page, testInfo, `guide-${testInfo.project.name}`);
  await page.keyboard.press("Escape");
  await expect(page.locator("#guideDialog")).toBeHidden();
  await expect(page.locator("#guideBtn")).toBeFocused();
});

test("blocked browser storage does not prevent joining or opening settings", async ({ page }, testInfo) => {
  const errors: string[] = [];
  page.on("pageerror", (error) => errors.push(error.message));
  await page.addInitScript(() => {
    for (const kind of ["localStorage", "sessionStorage"]) {
      Object.defineProperty(window, kind, { get() { throw new DOMException("blocked", "SecurityError"); } });
    }
  });
  await joinArena(page, "NoStorage");
  await page.locator(testInfo.project.name === "desktop" ? "#settingsBtn" : "#mobileInfoBtn").click();
  await expect(page.locator("#settingsPanel")).toBeVisible();
  await page.locator("#settingsEffectsBtn").click();
  await expect(page.locator("#settingsEffectsBtn")).toHaveAttribute("aria-pressed", "false");
  expect(errors).toEqual([]);
});

test("leaving a match returns to the lobby and supports a fresh join", async ({ page }, testInfo) => {
  await joinArena(page, "Traveler");
  await page.locator(testInfo.project.name === "desktop" ? "#settingsBtn" : "#mobileInfoBtn").click();
  await page.locator("#leaveBtn").click();
  await expect(page.locator("#joinPanel")).toBeVisible();
  await expect(page.locator("#settingsPanel")).toBeHidden();
  await expect(page.locator("#status")).toHaveText("online");
  await page.locator("#joinBtn").click();
  await expect(page.locator("#joinPanel")).toBeHidden();
  await expect(page.locator("#players")).not.toHaveText("0");
});

test("round progression counts a completed round once across resync and reload", async ({ page }) => {
  await page.goto("/");
  await page.evaluate(() => {
    const experience = (window as any).VixExperience;
    const player = { id: "qa-player", score: 0, bot: false };
    const round = { id: "qa-round", phase: "active", lastWinner: { id: player.id } };
    experience.observe(player, "qa-progress", round);
    player.score = 60;
    experience.observe(player, "qa-progress", round);
    round.phase = "intermission";
    experience.observe(player, "qa-progress", round);
    experience.observe(player, "qa-progress", round);
    experience.flush();
  });
  await page.reload();
  await page.evaluate(() => {
    (window as any).VixExperience.observe({ id: "qa-player", score: 60, bot: false }, "qa-progress",
      { id: "qa-round", phase: "intermission", lastWinner: { id: "qa-player" } });
  });
  await page.locator("#lobbyProgressBtn").click();
  await expect(page.locator('#progressDialog [data-progress="rounds"]')).toHaveText("1");
  await expect(page.locator('#progressDialog [data-progress="wins"]')).toHaveText("1");
  await expect(page.locator('#progressDialog [data-progress="best"]')).toHaveText("60");
  await expect(page.locator('#progressDialog [data-progress="points"]')).toHaveText("60");
  await expect(page.locator("#achievementList .earned")).toHaveCount(3);
});

test("resume tokens stay in tab storage and abilities advance local milestones", async ({ page }, testInfo) => {
  await joinArena(page, "Abilities");
  const tokens = await page.evaluate(() => ({
    local: Object.keys(localStorage).filter((key) => key.startsWith("vix.resume.")),
    tab: Object.keys(sessionStorage).filter((key) => key.startsWith("vix.resume."))
  }));
  expect(tokens.local).toHaveLength(0);
  expect(tokens.tab).toHaveLength(1);
  await page.locator("#dashBtn").click();
  await expect.poll(() => page.evaluate(() => JSON.parse(localStorage.getItem("vix.progress.v1") || "{}").abilities || 0)).toBeGreaterThan(0);
  await page.locator(testInfo.project.name === "desktop" ? "#settingsBtn" : "#mobileInfoBtn").click();
  await page.locator("#settingsProgressBtn").click();
  const results = await new AxeBuilder({ page }).include("#progressDialog").analyze();
  expect(results.violations).toEqual([]);
});

test("narrow phone lobby and dialogs stay inside the screen", async ({ page }, testInfo) => {
  test.skip(testInfo.project.name !== "mobile-portrait", "additional narrow phone coverage");
  await page.setViewportSize({ width: 320, height: 568 });
  await page.goto("/");
  await page.locator("#guideBtn").click();
  await expect(page.locator("#guideDialog")).toBeVisible();
  await expectNoHorizontalOverflow(page);
  await saveViewportScreenshot(page, testInfo, "guide-small-phone");
});

test("spectator camera cycles players and can join the match", async ({ page }) => {
  await page.goto("/");
  const room = `watch-${Date.now().toString(36)}`;
  await page.locator("#roomInput").fill(room);
  await page.evaluate(async (code) => {
    const actors: WebSocket[] = [];
    (window as any).testActors = actors;
    await Promise.all(["Scout A", "Scout B"].map((name) => new Promise<void>((resolve, reject) => {
      const ws = new WebSocket(`${location.protocol === "https:" ? "wss:" : "ws:"}//${location.host}/ws`);
      actors.push(ws);
      ws.onopen = () => ws.send(JSON.stringify({ type: "join", room: code, name }));
      ws.onerror = () => reject(new Error("spectator fixture connection failed"));
      ws.onmessage = (event) => { if (JSON.parse(String(event.data)).type === "welcome") resolve(); };
    })));
  }, room);
  await page.locator("#watchBtn").click();
  await expect(page.locator("#spectatorBar")).toBeVisible();
  await expect(page.locator("#spectatorTargetLabel")).toHaveText(/^Watching /);
  await page.locator("#spectatorNextBtn").click();
  await page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
  const first = await page.locator("#spectatorTargetLabel").textContent();
  await page.locator("#spectatorNextBtn").click();
  await expect(page.locator("#spectatorTargetLabel")).not.toHaveText(first!);
  await page.locator("#spectatorJoinBtn").click();
  await expect(page.locator("#spectatorBar")).toBeHidden();
  await expect(page.locator(".ability-bar")).toBeVisible();
});
