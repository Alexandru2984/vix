// Renders public/ro.html from public/index.html and the page dictionary, so
// both languages always share one markup. With --check it only reports drift.
import { readFileSync, writeFileSync } from "node:fs";

const file = (path) => new URL(`../${path}`, import.meta.url);
const dictionary = JSON.parse(readFileSync(file("scripts/pages.ro.json"), "utf8"));
const unchanged = new Set(["Vix", "Arena", "Magnet", "Chat", "Space", "Shift", "E", "#", "0", "3:00", "–", "VixArena", "•••••-•••••-•••••-•••••", "XXXXX-XXXXX-XXXXX-XXXXX"]);
const used = new Set();
const missing = new Set();

function translate(text) {
  const key = text.trim();
  if (!key) return text;
  if (key in dictionary) {
    used.add(key);
    return text.replace(key, () => dictionary[key]);
  }
  if (!unchanged.has(key)) missing.add(key);
  return text;
}

const site = "https://vix.micutu.com/";
const source = readFileSync(file("public/index.html"), "utf8");
const [head, body] = source.split(/(?=<body)/);

const page = head
  .replace('<html lang="en">', '<html lang="ro">')
  .replace(/(<title>)([^<]+)/, (_, tag, text) => tag + translate(text))
  .replace(/(<meta (?:name|property)="(?:description|og:title|og:description|og:image:alt)" content=")([^"]+)/g, (_, tag, text) => tag + translate(text))
  .replace(`<link rel="canonical" href="${site}">`, `<link rel="canonical" href="${site}ro">`)
  .replace(`<meta property="og:url" content="${site}">`, `<meta property="og:url" content="${site}ro">`)
  .replace('content="en_US"', 'content="ro_RO"')
  .replace(`"url": "${site}"`, `"url": "${site}ro"`)
  .replace(/("description": ")([^"]+)/, (_, tag, text) => tag + translate(text))
  + body
    .replace('<a id="languageLink" href="/ro" hreflang="ro" lang="ro">Română</a>', '<a id="languageLink" href="/" hreflang="en" lang="en">\u0000</a>')
    .replace(/(\s(?:aria-label|placeholder)=")([^"]+)/g, (_, tag, text) => tag + translate(text))
    .replace(/>([^<>]+)</g, (_, text) => `>${text === "\u0000" ? "English" : translate(text)}<`);

const stale = Object.keys(dictionary).filter((key) => !used.has(key));
if (missing.size || stale.length) {
  for (const text of missing) console.error(`not translated: ${text}`);
  for (const text of stale) console.error(`no longer used: ${text}`);
  process.exit(1);
}
if (process.argv.includes("--check")) {
  let current = "";
  try { current = readFileSync(file("public/ro.html"), "utf8"); } catch { /* reported below */ }
  if (current !== page) {
    console.error("public/ro.html is out of date; run: node scripts/build_pages.mjs");
    process.exit(1);
  }
  console.log("pages ok");
} else {
  writeFileSync(file("public/ro.html"), page);
  console.log("wrote public/ro.html");
}
