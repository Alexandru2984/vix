import { expect, test } from "@playwright/test";

test("room invitations share the public canonical and social preview", async ({ page }) => {
  await page.goto("/?room=qa-invite");
  await expect(page.locator('link[rel="canonical"]')).toHaveAttribute("href", "https://vix.micutu.com/");
  await expect(page.locator('meta[property="og:url"]')).toHaveAttribute("content", "https://vix.micutu.com/");
  await expect(page.locator('meta[property="og:image"]')).toHaveAttribute("content", "https://vix.micutu.com/social-card.png");
  await expect(page.locator('meta[name="description"]')).toHaveAttribute("content", /multiplayer arena/);
  await page.goto("/stats");
  await expect(page.locator('meta[name="robots"]')).toHaveAttribute("content", "noindex,follow");
});

test("crawler discovery files and social image use valid formats", async ({ request }) => {
  const robots = await request.get("/robots.txt");
  expect(robots.status()).toBe(200);
  expect(robots.headers()["content-type"]).toContain("text/plain");
  expect(await robots.text()).toContain("Sitemap: https://vix.micutu.com/sitemap.xml");
  const sitemap = await request.get("/sitemap.xml");
  expect(sitemap.status()).toBe(200);
  expect(sitemap.headers()["content-type"]).toContain("application/xml");
  expect(await sitemap.text()).toContain("<loc>https://vix.micutu.com/docs</loc>");
  const social = await request.get("/social-card.png");
  expect(social.status()).toBe(200);
  expect(social.headers()["content-type"]).toContain("image/png");
  const bytes = await social.body();
  expect(bytes.subarray(0, 8).toString("hex")).toBe("89504e470d0a1a0a");
  expect(bytes.readUInt32BE(16)).toBe(1200);
  expect(bytes.readUInt32BE(20)).toBe(630);
});
