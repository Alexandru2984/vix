import { expect, test } from "@playwright/test";
import { collectErrors, expectApart, expectInsideViewport, expectTouchTarget, isTouch, join, uniqueRoom, Wire } from "./helpers";

test("a player joins, moves on the server and sees the court", async ({ page }, testInfo) => {
  const errors = collectErrors(page);
  const { wire, name } = await join(page, { name: "Mover" });
  await expect(page.locator("#clock")).toHaveText(/^\d:\d\d$/);
  await expect(page.locator("#standings .me b")).toHaveText(name);

  const colors = await page.locator("#arena").evaluate((canvas: HTMLCanvasElement) => {
    const { data } = canvas.getContext("2d")!.getImageData(0, 0, canvas.width, canvas.height);
    const seen = new Set<number>();
    for (let i = 0; i < data.length; i += 4 * 997) seen.add((data[i] << 16) | (data[i + 1] << 8) | data[i + 2]);
    return seen.size;
  });
  expect(colors).toBeGreaterThan(5);

  const start = { x: wire.player.x, y: wire.player.y };
  // Diagonally and toward the middle: a wall in the way only turns this into
  // a slide along it.
  const right = start.x < 1000;
  const down = start.y < 600;
  if (isTouch(testInfo.project.name)) {
    const client = await page.context().newCDPSession(page);
    const { width, height } = page.viewportSize()!;
    const point = { x: width * 0.25, y: height * 0.7 };
    await client.send("Input.dispatchTouchEvent", { type: "touchStart", touchPoints: [point] });
    await client.send("Input.dispatchTouchEvent", { type: "touchMove", touchPoints: [{ x: point.x + (right ? 40 : -40), y: point.y + (down ? 40 : -40) }] });
    await expect(page.locator("#stick")).toHaveClass(/held/);
    await expect.poll(() => Math.abs(wire.player.x - start.x) + Math.abs(wire.player.y - start.y)).toBeGreaterThan(40);
    await client.send("Input.dispatchTouchEvent", { type: "touchEnd", touchPoints: [] });
    await expect(page.locator("#stick")).not.toHaveClass(/held/);
  } else {
    const keys = [right ? "KeyD" : "ArrowLeft", down ? "KeyS" : "ArrowUp"];
    for (const key of keys) await page.keyboard.down(key);
    await expect.poll(() => Math.abs(wire.player.x - start.x) + Math.abs(wire.player.y - start.y)).toBeGreaterThan(40);
    for (const key of keys) await page.keyboard.up(key);
  }
  await page.waitForTimeout(300);
  const stopped = wire.player.x;
  await page.waitForTimeout(400);
  expect(Math.abs(wire.player.x - stopped)).toBeLessThan(1);
  expect(errors).toEqual([]);
});

test("abilities reach the server and show their cooldown", async ({ page }, testInfo) => {
  const { wire } = await join(page);
  const button = page.locator("#dashBtn");
  await expect(button).toHaveClass(/ready/);
  if (isTouch(testInfo.project.name)) await button.tap(); else await page.keyboard.press("Space");
  await expect.poll(() => wire.messages.filter((message) => message.type === "ability" && message.id === wire.me && message.ability === "dash").length).toBe(1);
  await expect(button).not.toHaveClass(/ready/);
  await expect(button).toHaveClass(/ready/, { timeout: 5_000 });
  if (isTouch(testInfo.project.name)) await page.locator("#shieldBtn").tap(); else await page.locator("#shieldBtn").click();
  await expect(page.locator("#shieldBtn")).toHaveClass(/active/);
  expect(wire.count("error")).toBe(0);
});

test("a round ends with results, a vote and the chosen court", async ({ page }) => {
  test.setTimeout(120_000);
  const errors = collectErrors(page);
  const { wire, name } = await join(page, { name: "Finisher" });
  const results = page.locator("#results");
  await expect(results).toBeVisible({ timeout: 60_000 });
  await expect(page.locator("#resultsRows .me b")).toHaveText(name);
  await expect(page.locator("#resultsYou")).toContainText("XP");
  await expectInsideViewport(page, "#results", "#resultsHide", "#shareBtn");

  const vote = page.locator("#voteOptions button").nth(1);
  const map = await vote.getAttribute("data-map");
  await vote.click();
  await expect(vote).toHaveAttribute("aria-pressed", "true");
  await expect(vote).toContainText("1 vote");
  await expect(results).toBeHidden({ timeout: 20_000 });
  await expect.poll(() => wire.round.map).toBe(map);
  await page.locator("#menuBtn").click();
  await page.locator("#menuDialog [data-open=profileDialog]").click();
  await expect(page.locator("#achievementList .earned")).not.toHaveCount(0);
  expect(errors).toEqual([]);
});

test("chat shows text literally and muting hides a player", async ({ page, browser, baseURL }) => {
  const { room } = await join(page, { name: "Reader" });
  const other = await browser.newPage({ baseURL });
  await join(other, { name: "Writer", room });

  await other.keyboard.press("Enter");
  await other.locator("#chatInput").fill('<img src=x onerror="window.hacked=1"> hello');
  await other.keyboard.press("Enter");
  await expect(page.locator("#feed")).toContainText('<img src=x onerror="window.hacked=1"> hello');
  await expect(page.locator("#chatBadge")).toHaveText("1");
  await page.locator("#chatBtn").click();
  await expect(page.locator("#chatBadge")).toBeHidden();
  await expect(page.locator("#chatInput")).toBeFocused();
  await expect(page.locator("#chatLog img")).toHaveCount(0);
  expect(await page.evaluate(() => (window as any).hacked)).toBeUndefined();

  await page.getByRole("button", { name: "Writer" }).click();
  await expect(page.locator("#chatLog")).toContainText("Muted Writer");
  await other.waitForTimeout(1100);
  await other.locator("#chatInput").fill("second message");
  await other.keyboard.press("Enter");
  await expect(other.locator("#chatLog")).toContainText("second message");
  await expect(page.locator("#chatLog")).not.toContainText("second message");
  await other.close();
});

test("emotes are delivered to the room", async ({ page }) => {
  const { wire } = await join(page);
  await page.locator("#emoteBtn").click();
  await expectTouchTarget(page.locator("#emotes button"));
  await page.getByRole("button", { name: "GG" }).click();
  await expect(page.locator("#emotes")).toBeHidden();
  await expect.poll(() => wire.messages.find((message) => message.type === "emote")?.emote).toBe("gg");
});

test("leaving returns to the lobby and a new match can start", async ({ page }) => {
  await join(page);
  await page.locator("#menuBtn").click();
  await page.locator("#leaveBtn").click();
  await expect(page.locator("#lobby")).toBeVisible();
  await expect(page.locator("#hud")).toBeHidden();
  expect(new URL(page.url()).search).toBe("");
  await page.locator("#playBtn").click();
  await expect(page.locator("#hud")).toBeVisible();
  await expect(page.locator("#lobby")).toBeHidden();
});

test("a reload resumes the same player", async ({ page }) => {
  const { wire } = await join(page);
  const before = wire.me;
  await page.reload();
  await expect(page.locator("#hud")).toBeVisible();
  await expect.poll(() => wire.count("welcome")).toBe(2);
  expect(wire.me).toBe(before);
  expect(await page.evaluate(() => Object.keys(localStorage).filter((key) => key.includes("resume")))).toEqual([]);
});

test("a dropped connection recovers without losing the player", async ({ page }) => {
  let drop = () => {};
  await page.routeWebSocket(/\/ws$/, (socket) => {
    const server = socket.connectToServer();
    drop = () => { server.close(); socket.close({ code: 1001 }); };
  });
  await page.goto(`/?room=${uniqueRoom()}`);
  await page.locator("#nameInput").fill("Dropper");
  await page.locator("#playBtn").click();
  const own = page.locator("#standings .me b");
  await expect(own).toHaveText("Dropper");
  drop();
  await expect(page.locator("#connection")).toBeVisible();
  await expect(page.locator("#connection")).toBeHidden({ timeout: 10_000 });
  // A lost resume token would come back as a second player with a suffix.
  await expect(own).toHaveText("Dropper");
});

test("a spectator follows players and can join", async ({ page, browser, baseURL }) => {
  const room = uniqueRoom("watch");
  const players = await browser.newContext({ baseURL });
  for (const name of ["Scout A", "Scout B"]) await join(await players.newPage(), { name, room });

  const wire = new Wire(page);
  await page.goto(`/?room=${room}`);
  await page.locator("#watchBtn").click();
  const label = page.locator("#spectatorLabel");
  await expect(label).toHaveText(/^Watching /);
  await expect(page.locator("#abilities")).toBeHidden();
  const next = page.locator("#spectatorNext");
  await next.click();
  await page.waitForTimeout(100);
  const first = (await label.textContent())!;
  await next.click();
  await expect(label).not.toHaveText(first);
  await expectInsideViewport(page, "#spectatorBar");
  await page.locator("#spectatorJoin").click();
  await expect(page.locator("#spectatorBar")).toBeHidden();
  await expect(page.locator("#abilities")).toBeVisible();
  await expect.poll(() => Boolean(wire.player)).toBe(true);
  await players.close();
});

test("the game works when the browser blocks storage", async ({ page }) => {
  const errors = collectErrors(page);
  await page.addInitScript(() => {
    for (const kind of ["localStorage", "sessionStorage"]) Object.defineProperty(window, kind, { get() { throw new DOMException("blocked", "SecurityError"); } });
  });
  await join(page);
  await page.locator("#menuBtn").click();
  await page.locator("#effectsInput").uncheck();
  await expect(page.locator("#effectsInput")).not.toBeChecked();
  expect(errors).toEqual([]);
});

test("the HUD fits the screen without collisions", async ({ page }, testInfo) => {
  await join(page);
  const parts = ["#scoreboard", "#standings", "#minimap", ".tools", "#abilities"];
  if (isTouch(testInfo.project.name)) parts.push("#stick");
  await expectInsideViewport(page, ...parts);
  await expectApart(page, ...parts);
  await expectTouchTarget(page.locator(".tools button, #abilities button"));
  await page.screenshot({ path: testInfo.outputPath("hud.png") });

  await page.locator("#chatBtn").click();
  await expectInsideViewport(page, "#chatForm");
  await page.keyboard.press("Escape");
  await expect(page.locator("#chat")).toBeHidden();
});
