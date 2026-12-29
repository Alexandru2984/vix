import { expect, test } from "@playwright/test";

const site = "https://vix.micutu.com";

test("invitations share the canonical address and preview of the page", async ({ page }) => {
  await page.goto("/?room=qa-invite");
  await expect(page.locator('link[rel="canonical"]')).toHaveAttribute("href", `${site}/`);
  await expect(page.locator('meta[property="og:image"]')).toHaveAttribute("content", `${site}/social-card.png`);
  for (const [language, href] of [["en", `${site}/`], ["ro", `${site}/ro`], ["x-default", `${site}/`]]) {
    await expect(page.locator(`link[hreflang="${language}"][rel="alternate"]`)).toHaveAttribute("href", href);
  }
  await page.goto("/ro");
  await expect(page.locator('link[rel="canonical"]')).toHaveAttribute("href", `${site}/ro`);
  await expect(page.locator("h1")).toHaveText(/Vix\s*Arena/);
});

test("crawlers can read the page without running scripts", async ({ request }) => {
  for (const path of ["/", "/ro"]) {
    const html = await (await request.get(path)).text();
    expect(html).toContain("<h1");
    const data = JSON.parse(html.match(/<script type="application\/ld\+json">([\s\S]*?)<\/script>/)![1]);
    expect(data["@type"]).toBe("VideoGame");
  }
});

test("discovery files and the social image use valid formats", async ({ request }) => {
  const robots = await request.get("/robots.txt");
  expect(robots.headers()["content-type"]).toContain("text/plain");
  expect(await robots.text()).toContain(`Sitemap: ${site}/sitemap.xml`);
  const sitemap = await request.get("/sitemap.xml");
  expect(sitemap.headers()["content-type"]).toContain("application/xml");
  const locations = [...(await sitemap.text()).matchAll(/<loc>([^<]+)<\/loc>/g)].map(([, url]) => url);
  expect(locations).toEqual([`${site}/`, `${site}/ro`, `${site}/docs`]);
  for (const url of locations) expect((await request.get(new URL(url).pathname)).status()).toBe(200);
  const image = await request.get("/social-card.png");
  expect(image.headers()["content-type"]).toContain("image/png");
  const bytes = await image.body();
  expect([bytes.readUInt32BE(16), bytes.readUInt32BE(20)]).toEqual([1200, 630]);
});
