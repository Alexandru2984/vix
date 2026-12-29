import { expect, test } from "@playwright/test";
import { collectErrors, expectInsideViewport, expectNoHorizontalOverflow, expectTouchTarget, isTouch, uniqueRoom, Wire } from "./helpers";

test("the headline and the play button are visible without scrolling", async ({ page }, testInfo) => {
  const errors = collectErrors(page);
  for (const path of ["/", "/ro"]) {
    await page.goto(path);
    await expectInsideViewport(page, "h1", "#nameInput", "#playBtn");
    await expectNoHorizontalOverflow(page);
    await expectTouchTarget(page.locator("#playPanel button:not(.link), #playPanel input[type=text]"), 42);
  }
  await page.screenshot({ path: testInfo.outputPath("lobby.png") });
  expect(errors).toEqual([]);
});

test("small phones show the whole form", async ({ page }, testInfo) => {
  test.skip(testInfo.project.name !== "mobile-portrait", "phone sizes only");
  for (const [width, height] of [[320, 568], [360, 640], [375, 667]]) {
    await page.setViewportSize({ width, height });
    for (const path of ["/", "/ro"]) {
      await page.goto(path);
      await expectNoHorizontalOverflow(page);
      await expectInsideViewport(page, "h1", "#playBtn");
    }
    await page.locator("#lookBtn").click();
    await expectNoHorizontalOverflow(page);
    await expectInsideViewport(page, "#profileDialog");
  }
});

for (const mode of ["rush", "crown", "teams"]) {
  test(`${mode} opens a public match in that mode`, async ({ page }) => {
    const wire = new Wire(page);
    await page.goto("/");
    await page.locator(`.mode.${mode}`).click();
    await page.locator("#playBtn").click();
    await expect(page.locator("#hud")).toBeVisible();
    await expect.poll(() => wire.round.mode).toBe(mode);
    expect(new URL(page.url()).search).toBe("");
    await page.reload();
    await expect.poll(() => wire.count("welcome")).toBe(2);
  });
}

test("playing with friends creates an invitation that others can open", async ({ page, browser, baseURL }) => {
  const host = new Wire(page);
  await page.goto("/");
  await page.locator(".mode.teams").click();
  await page.locator("#friendsBtn").click();
  await expect(page).toHaveURL(/\?room=[a-hjkmnp-z02-9]{4}-[a-hjkmnp-z02-9]{4}$/);
  await expect(page.locator("#toast")).toHaveClass(/shown/);
  await expect.poll(() => host.round.mode).toBe("teams");

  const guest = await browser.newPage({ baseURL });
  const wire = new Wire(guest);
  await guest.goto(page.url());
  await expect(guest.locator("#inviteCode")).toHaveText(new URL(page.url()).searchParams.get("room")!);
  await expect(guest.locator("#playBtn")).toHaveText("Join room");
  await guest.locator("#playBtn").click();
  await expect.poll(() => [...wire.players.values()].filter((player) => !player.bot).length).toBe(2);
  expect(wire.round.mode).toBe("teams");
  await guest.close();
});

test("an invitation can be declined", async ({ page }) => {
  await page.goto("/?room=some-room");
  await expect(page.locator("#modePicker")).toBeHidden();
  await page.locator("#inviteCancel").click();
  await expect(page.locator("#modePicker")).toBeVisible();
  await expect(page.locator("#playBtn")).toHaveText("Play");
  expect(new URL(page.url()).search).toBe("");
});

test("the look is chosen once and used in the match", async ({ page }) => {
  await page.goto("/");
  const given = () => page.locator("#colorPicker input:checked").getAttribute("value");
  const first = await given();
  await page.reload();
  expect(await given()).toBe(first);
  await page.locator("#lookBtn").click();
  await page.locator('#colorPicker input[value="4"]').check({ force: true });
  await page.locator('#skinPicker input[value="ring"]').check({ force: true });
  await expect(page.locator('#skinPicker input[value="fox"]')).toBeDisabled();
  await page.keyboard.press("Escape");
  await expect(page.locator("#lookBtn")).toBeFocused();
  const wire = new Wire(page);
  // An empty room: colours already taken by others are replaced.
  await page.goto(`/?room=${uniqueRoom()}`);
  await page.locator("#playBtn").click();
  await expect.poll(() => (wire.player as any)?.skin).toBe("ring");
  expect((wire.player as any).color).toBe("#19c9c0");
});

test("the leaderboard switches periods and survives an outage", async ({ page }) => {
  const periods: string[] = [];
  await page.route("**/api/leaderboard?**", (route) => {
    const period = new URL(route.request().url()).searchParams.get("period")!;
    periods.push(period);
    if (period === "all") return route.fulfill({ status: 503, body: "" });
    return route.fulfill({ json: { entries: period === "day" ? [] : [{ rank: 1, name: "<b>Ana</b>", wins: 3, rounds: 9, bestScore: 1200 }] } });
  });
  await page.goto("/");
  await expect(page.locator("#boardRows th")).toHaveText("<b>Ana</b>");
  await page.locator("[data-period=day]").click();
  await expect(page.locator("#boardEmpty")).toContainText("No finished rounds yet");
  await page.locator("[data-period=all]").click();
  await expect(page.locator("#boardEmpty")).toContainText("not available");
  expect(periods).toEqual(["week", "day", "all"]);
});

test("an unreachable server is explained and the form works again", async ({ page }) => {
  await page.routeWebSocket(/\/ws$/, (socket) => socket.close({ code: 1011 }));
  await page.goto("/");
  await page.locator("#playBtn").click();
  await expect(page.locator("#joinError")).toContainText("Could not reach the server", { timeout: 15_000 });
  await expect(page.locator("#playBtn")).toBeEnabled();
});

test.describe("language", () => {
  test.use({ locale: "ro-RO" });
  test("Romanian browsers get the Romanian page until they choose otherwise", async ({ page }) => {
    await page.goto("/?room=prieteni");
    await expect(page).toHaveURL(/\/ro\?room=prieteni$/);
    await expect(page.locator("html")).toHaveAttribute("lang", "ro");
    await expect(page.locator("#playBtn")).toHaveText("Intră în cameră");
    await page.locator("#languageLink").click();
    await expect(page.locator("html")).toHaveAttribute("lang", "en");
    await page.goto("/");
    await expect(page.locator("#playBtn")).toHaveText("Play");
    await expect(page.locator("html")).toHaveAttribute("lang", "en");
  });
});

test("public pages load without errors", async ({ page }, testInfo) => {
  const errors = collectErrors(page);
  for (const [path, heading] of [["/docs", "How to play"], ["/stats", "Statistics"]]) {
    await page.goto(path);
    await expect(page.locator("h1")).toHaveText(heading);
    await expectNoHorizontalOverflow(page);
  }
  await expect(page.locator("#figures dd").first()).toHaveText(/^\d+$/);
  await page.getByRole("button", { name: "Today" }).click();
  await expect(page.getByRole("button", { name: "Today" })).toHaveAttribute("aria-pressed", "true");
  expect(errors).toEqual([]);
  const missing = await page.goto("/no-such-page");
  expect(missing!.status()).toBe(404);
  await expect(page.locator("h1")).toHaveText("Out of bounds");
  if (isTouch(testInfo.project.name)) await expectNoHorizontalOverflow(page);
});
