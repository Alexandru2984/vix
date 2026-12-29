import { expect, type Locator, type Page } from "@playwright/test";

type Player = { id: string; name: string; x: number; y: number; score: number; bot: boolean };
type Message = Record<string, any>;

// Follows what the server really sends, so tests check effects and not markup.
export class Wire {
  messages: Message[] = [];
  players = new Map<string, Player>();
  round: Message = {};
  me = "";

  constructor(page: Page) {
    page.on("websocket", (socket) => socket.on("framereceived", ({ payload }) => {
      const message = JSON.parse(String(payload)) as Message;
      if (message.type === "welcome") this.me = message.id ?? "";
      if (message.type === "snapshot") this.players.clear();
      if (message.type.startsWith("snapshot")) {
        for (const player of message.players ?? []) this.players.set(player.id, player);
        for (const id of message.removedPlayers ?? []) this.players.delete(id);
        if (message.round) this.round = message.round;
      } else this.messages.push(message);
    }));
  }

  get player() { return this.players.get(this.me)!; }
  count(type: string) { return this.messages.filter((message) => message.type === type).length; }
}

export const uniqueRoom = (prefix = "qa") => `${prefix}-${Date.now().toString(36).slice(-5)}${Math.random().toString(36).slice(2, 6)}`;

export async function join(page: Page, { name = "Tester", room = uniqueRoom(), path = "/" } = {}) {
  const wire = new Wire(page);
  await page.goto(`${path}?room=${room}`);
  await page.locator("#nameInput").fill(name);
  await page.locator("#playBtn").click();
  await expect(page.locator("#hud")).toBeVisible();
  await expect(page.locator("#lobby")).toBeHidden();
  await expect.poll(() => Boolean(wire.player)).toBe(true);
  return { wire, room, name };
}

export const isTouch = (project: string) => project !== "desktop";

export function collectErrors(page: Page) {
  const errors: string[] = [];
  page.on("pageerror", (error) => errors.push(error.message));
  page.on("console", (message) => { if (message.type() === "error") errors.push(message.text()); });
  return errors;
}

export async function expectNoHorizontalOverflow(page: Page) {
  const { scroll, client } = await page.evaluate(() => ({ scroll: document.documentElement.scrollWidth, client: document.documentElement.clientWidth }));
  expect(scroll).toBeLessThanOrEqual(client);
}

export async function expectInsideViewport(page: Page, ...selectors: string[]) {
  const { width, height } = page.viewportSize()!;
  for (const selector of selectors) {
    const box = await page.locator(selector).boundingBox();
    expect(box, selector).not.toBeNull();
    expect(box!.x >= 0 && box!.y >= 0 && box!.x + box!.width <= width + 0.5 && box!.y + box!.height <= height + 0.5, `${selector} leaves the screen: ${JSON.stringify(box)}`).toBe(true);
  }
}

export async function expectApart(page: Page, ...selectors: string[]) {
  const boxes = await Promise.all(selectors.map(async (selector) => ({ selector, box: (await page.locator(selector).boundingBox())! })));
  for (const [index, a] of boxes.entries()) {
    for (const b of boxes.slice(index + 1)) {
      const apart = a.box.x + a.box.width <= b.box.x || b.box.x + b.box.width <= a.box.x || a.box.y + a.box.height <= b.box.y || b.box.y + b.box.height <= a.box.y;
      expect(apart, `${a.selector} overlaps ${b.selector}`).toBe(true);
    }
  }
}

export async function expectTouchTarget(locator: Locator, size = 44) {
  for (const target of await locator.all()) {
    if (!(await target.isVisible())) continue;
    const box = (await target.boundingBox())!;
    expect(Math.min(box.width, box.height), await target.evaluate((element) => element.id || element.textContent)).toBeGreaterThanOrEqual(size);
  }
}
