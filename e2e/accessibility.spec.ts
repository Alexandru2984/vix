import { AxeBuilder } from "@axe-core/playwright";
import { expect, test, type Page } from "@playwright/test";
import { join } from "./helpers";

async function expectAccessible(page: Page, label: string) {
  const { violations } = await new AxeBuilder({ page }).analyze();
  expect(violations.map(({ id, nodes }) => ({ label, id, nodes: nodes.map((node) => node.html.slice(0, 120)) }))).toEqual([]);
}

test("pages and dialogs pass automated accessibility checks", async ({ page }) => {
  test.setTimeout(60_000);
  for (const path of ["/", "/ro", "/docs", "/stats", "/offline.html", "/missing"]) {
    await page.goto(path);
    await expectAccessible(page, path);
  }
  await page.goto("/");
  await page.locator("#lookBtn").click();
  await expectAccessible(page, "profile");
});

test("the match interface passes automated accessibility checks", async ({ page }) => {
  await join(page);
  await expectAccessible(page, "match");
  await page.locator("#chatBtn").click();
  await expectAccessible(page, "chat");
  await page.keyboard.press("Escape");
  await page.locator("#menuBtn").click();
  await expectAccessible(page, "menu");
});

test("the keyboard reaches the form with a visible focus", async ({ page }, testInfo) => {
  test.skip(testInfo.project.name !== "desktop", "keyboard navigation");
  await page.goto("/");
  const visited: string[] = [];
  for (let i = 0; i < 14 && visited.at(-1) !== "playBtn"; i++) {
    await page.keyboard.press("Tab");
    const focused = page.locator(":focus");
    visited.push(await focused.evaluate((element) => element.id || element.textContent!.trim()));
    // The mode radio is invisible; its card carries the outline.
    const outline = await focused.evaluate((element) => getComputedStyle(element.matches(".mode input") ? element.parentElement! : element).outlineStyle);
    expect(outline, visited.at(-1)).toBe("solid");
  }
  expect(visited).toContain("nameInput");
  expect(visited.at(-1)).toBe("playBtn");
});
