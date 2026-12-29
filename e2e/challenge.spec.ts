import { AxeBuilder } from "@axe-core/playwright";
import { expect, test, type Page } from "@playwright/test";
import { collectErrors, expectInsideViewport, expectNoHorizontalOverflow, uniqueRoom, Wire } from "./helpers";

// Names are reserved for good on the test server, so every test uses its own.
const uniqueName = () => `T${Math.random().toString(36).slice(2, 9)}`;

async function expectAccessible(page: Page, include: string) {
  const { violations } = await new AxeBuilder({ page }).include(include).analyze();
  expect(violations.map(({ id, nodes }) => ({ id, nodes: nodes.map((node) => node.html.slice(0, 120)) }))).toEqual([]);
}

async function reserve(page: Page, name: string) {
  await page.locator("#nameInput").fill(name);
  await page.locator("#lookBtn").click();
  await page.locator("#reserveBtn").click();
}

test("the first daily round counts, can be passed on and is followed by practice", async ({ page, browser, baseURL }, testInfo) => {
  test.setTimeout(120_000);
  const errors = collectErrors(page);
  const wire = new Wire(page);
  const name = uniqueName();
  await page.context().grantPermissions(["clipboard-read", "clipboard-write"]);
  // Phones would open the share sheet, which tests cannot see.
  await page.addInitScript(() => { Object.defineProperty(navigator, "canShare", { value: undefined }); });
  await page.goto("/");
  await expect(page.locator("#dailyCourt")).toHaveText(/^(Rush|Crown) · \w/);
  await expect(page.locator("#dailyNext")).toHaveText(/^Next one in \d+ h \d+ min$/);
  await page.locator("#nameInput").fill(name);
  await page.locator("#dailyBtn").click();
  await expect(page.locator("#hud")).toBeVisible();
  await expect.poll(() => wire.round.run?.official).toBe(true);
  await expect(page.locator("#banner")).toContainText("This round counts");
  await expect(page.locator("#modeLabel")).toContainText("Daily");
  expect(new URL(page.url()).search).toBe("");
  await page.locator("#menuBtn").click();
  await expect(page.locator("#menuRoom")).toContainText("Leaving ends your attempt");
  await expect(page.locator("#inviteBtn")).toBeHidden();
  await page.keyboard.press("Escape");
  await page.locator("#shieldBtn").click();

  // A reload is not a second attempt, and not the end of the first one.
  await page.reload();
  await expect.poll(() => wire.count("welcome")).toBe(2);
  await expect.poll(() => wire.round.run?.official).toBe(true);

  await expect(page.locator("#results")).toBeVisible({ timeout: 60_000 });
  await expect(page.locator("#resultsYou")).toContainText(/\d+ points: \d+\w\w of \d+ today/);
  await expect(page.locator("#voteTitle")).toHaveText(/^Next round in \d+ s$/);
  await expect(page.locator("#modeLabel")).toContainText("Daily");
  await expectInsideViewport(page, "#results", "#replayBtn", "#shareBtn", "#resultsHide");
  await expectAccessible(page, "#results");
  await page.screenshot({ path: testInfo.outputPath("daily-results.png") });
  await page.locator("#shareBtn").click();
  await expect.poll(() => page.evaluate(() => navigator.clipboard.readText())).toMatch(/\/\?challenge=[a-z0-9]{10}$/);
  const link = await page.evaluate(() => navigator.clipboard.readText());

  await page.locator("#replayBtn").click();
  await expect(page.locator("#results")).toBeHidden();
  await expect.poll(() => wire.round.run?.official).toBe(false);
  await expect(page.locator("#rightLabel")).toHaveText("to beat");
  await page.locator("#menuBtn").click();
  await page.locator("#leaveBtn").click();
  await expect(page.locator("#dailyPlay")).toHaveText("Practise today’s court");
  await expect(page.locator("#dailyYou")).toContainText(/^You: \d+\w\w of \d+ with \d+ points$/);
  await expect(page.locator("#daily")).toContainText(name);
  await expectNoHorizontalOverflow(page);
  expect(errors).toEqual([]);

  const friend = await (await browser.newContext({ baseURL })).newPage();
  const guest = new Wire(friend);
  await friend.goto(link);
  await expect(friend.locator("#inviteText")).toContainText(`${name} scored`);
  await expect(friend.locator("#inviteCode")).toContainText("Your first round counts");
  await expect(friend.locator("#modePicker")).toBeHidden();
  await expectAccessible(friend, "#playPanel");
  await friend.locator("#playBtn").click();
  await expect.poll(() => guest.round.run?.target?.name).toBe(name);
  await expect(friend.locator("#rightLabel")).toHaveText("to beat");
  expect(friend.url()).toBe(link);
  await friend.context().close();
});

test("any finished round can become a challenge", async ({ page }) => {
  test.setTimeout(90_000);
  const wire = new Wire(page);
  await page.context().grantPermissions(["clipboard-read", "clipboard-write"]);
  await page.addInitScript(() => { Object.defineProperty(navigator, "canShare", { value: undefined }); });
  await page.goto(`/?room=${uniqueRoom()}`);
  await page.locator("#playBtn").click();
  await expect(page.locator("#dashBtn")).toHaveClass(/ready/);
  await page.locator("#shieldBtn").click();
  await expect(page.locator("#results")).toBeVisible({ timeout: 60_000 });
  await expect(page.locator("#replayBtn")).toBeHidden();
  await page.locator("#shareBtn").click();
  await expect(page.locator("#toast")).toContainText("Challenge link copied", { timeout: 15_000 });
  await page.locator("#shareBtn").click();
  await page.waitForTimeout(300);
  expect(wire.count("shared")).toBe(1);
  await page.locator("#resultsHide").click();
  await page.locator("#menuBtn").click();
  await page.locator("#leaveBtn").click();
  await page.goto(await page.evaluate(() => navigator.clipboard.readText()));
  await page.locator("#playBtn").click();
  await expect.poll(() => wire.round.run).toMatchObject({ official: false });
  expect(wire.round.run.day).toBeUndefined();
});

test("expired and declined challenges lead back to the normal form", async ({ page }) => {
  await page.goto("/?challenge=zzzzzzzzzz");
  await expect(page.locator("#joinError")).toContainText("has expired");
  await expect(page.locator("#modePicker")).toBeVisible();
  await page.route("**/api/challenge?**", (route) => route.fulfill({ json: { id: "aaaaaaaaaa", name: "<i>Ana</i>", score: 1412, mode: "crown", map: "harbor", mapName: "Harbor" } }));
  await page.goto("/?challenge=aaaaaaaaaa");
  await expect(page.locator("#inviteText")).toContainText("<i>Ana</i> scored 1,412 points");
  await expect(page.locator("#inviteCode")).toHaveText("Crown · Harbor");
  await expect(page.locator("#playBtn")).toHaveText("Accept");
  await expectInsideViewport(page, "h1");
  await expectNoHorizontalOverflow(page);
  await page.locator("#inviteCancel").click();
  await expect(page.locator("#playBtn")).toHaveText("Play");
  expect(new URL(page.url()).search).toBe("");
});

test("a reserved name works on another device only with the code", async ({ page, browser, baseURL }) => {
  test.setTimeout(75_000);
  const errors = collectErrors(page);
  const name = uniqueName();
  await page.goto("/");
  await reserve(page, name);
  await expect(page.locator("#nameState")).toHaveText(`${name} is reserved for you. Save your player code.`);
  await expect(page.locator("#reserveBtn")).toBeHidden();
  await page.locator(".code summary").click();
  await expect(page.locator("#codeText")).toHaveText(/^•/);
  await page.locator("#codeShow").click();
  await expect(page.locator("#codeText")).toHaveText(/^([0-9A-HJKMNP-TV-Z]{5}-){3}[0-9A-HJKMNP-TV-Z]{5}$/);
  const code = (await page.locator("#codeText").textContent())!;
  await expectAccessible(page, "#profileDialog");
  await expectNoHorizontalOverflow(page);
  await page.locator("#profileDialog [data-close]").click();
  await page.reload();
  await page.locator("#lookBtn").click();
  await expect(page.locator("#nameState")).toHaveText(`${name} is reserved for you.`);
  await expect(page.locator("#codeText")).toHaveText(/^•/);
  expect(errors).toEqual([]);

  const other = await (await browser.newContext({ baseURL })).newPage();
  const room = uniqueRoom();
  await other.goto(`/?room=${room}`);
  await other.locator("#nameInput").fill(name.toUpperCase());
  await other.locator("#playBtn").click();
  await expect(other.locator("#joinError")).toContainText("This name is reserved");
  // The invitation is still there after the refusal.
  await expect(other.locator("#inviteCode")).toHaveText(room);
  await reserve(other, name);
  await expect(other.locator("#nameState")).toContainText("belongs to somebody else");
  await other.locator(".code summary").click();
  await other.locator("#codeInput").fill("not a code");
  await other.locator("#codeForm button").click();
  await expect(other.locator("#codeState")).toContainText("not a player code");
  await other.locator("#codeInput").fill(code.toLowerCase());
  await other.locator("#codeForm button").click();
  await expect(other.locator("#codeState")).toContainText("now uses that code");
  await other.locator("#reserveBtn").click();
  await expect(other.locator("#nameState")).toContainText(`${name} is reserved for you.`);
  await other.locator("#profileDialog [data-close]").click();
  await expect(other.locator("#joinError")).toBeHidden();
  await other.locator("#playBtn").click();
  await expect(other.locator("#standings .me b")).toHaveText(name);
  await other.context().close();
});

test("the daily challenge explains an outage", async ({ page }) => {
  await page.route("**/api/daily*", (route) => route.fulfill({ status: 503, body: "" }));
  await page.goto("/");
  await expect(page.locator("#dailyEmpty")).toContainText("not available");
  await expect(page.locator("#dailyBtn")).toBeEnabled();
});
