import { expect, test } from "@playwright/test";

test("the manifest describes an installable app", async ({ page, request }) => {
  await page.goto("/");
  const href = (await page.locator('link[rel="manifest"]').getAttribute("href"))!;
  const response = await request.get(href);
  expect(response.headers()["content-type"]).toContain("json");
  const manifest = await response.json();
  expect(manifest).toMatchObject({ name: "VixArena", display: "standalone", scope: "/" });
  await expect(page.locator('meta[name="theme-color"]')).toHaveAttribute("content", manifest.theme_color);
  for (const { src, sizes, type } of manifest.icons) {
    const icon = await request.get(src);
    expect(icon.headers()["content-type"]).toContain(type);
    if (type === "image/png") {
      const bytes = await icon.body();
      expect(`${bytes.readUInt32BE(16)}x${bytes.readUInt32BE(20)}`).toBe(sizes);
    }
  }
  expect(manifest.icons.filter((icon: any) => icon.type === "image/png").map((icon: any) => `${icon.sizes} ${icon.purpose}`)).toEqual(expect.arrayContaining(["192x192 any", "512x512 any", "512x512 maskable"]));
});

test("without a connection a recovery page appears, and only that is cached", async ({ page, context }) => {
  await page.goto("/");
  await page.waitForFunction(() => Boolean(navigator.serviceWorker.controller));
  await page.evaluate(() => Promise.all(["/api/state", "/styles.css?probe=1", "/js/main.js"].map((path) => fetch(path))));
  const cached = await page.evaluate(async () => {
    const urls: string[] = [];
    for (const name of await caches.keys()) for (const request of await (await caches.open(name)).keys()) urls.push(new URL(request.url).pathname + new URL(request.url).search);
    return urls.sort();
  });
  expect(cached).toEqual(["/fonts/archivo-latin.woff2", "/icons/icon.svg", "/offline.html", "/styles.css"]);
  await context.setOffline(true);
  await page.goto("/");
  await expect(page.getByRole("heading", { name: "You’re offline" })).toBeVisible();
  await context.setOffline(false);
  await page.getByRole("link", { name: "Try again" }).click();
  await expect(page.locator("#playBtn")).toBeVisible();
});

test("updates reach returning visitors", async ({ request }) => {
  for (const path of ["/", "/sw.js", "/styles.css", "/js/main.js"]) {
    const response = await request.get(path);
    expect(response.headers()["cache-control"], path).toBe("no-cache");
    const etag = response.headers().etag;
    expect(etag, path).toBeTruthy();
    expect((await request.get(path, { headers: { "If-None-Match": etag } })).status(), path).toBe(304);
  }
});
