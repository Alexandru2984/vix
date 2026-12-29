import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { test } from "node:test";
import romanian from "../public/js/ro.js";
import { achievements, challengesFor, dayKey } from "../public/js/progress.js";
import { skins } from "../public/js/theme.js";

const root = new URL("../", import.meta.url);
const read = (path) => readFileSync(new URL(path, root), "utf8");
const exists = (path) => existsSync(new URL(path, root));
const pages = readdirSync(new URL("public/", root)).filter((name) => name.endsWith(".html"));
const scripts = readdirSync(new URL("public/js/", root)).filter((name) => name !== "ro.js");
const routes = { "/": "/index.html", "/ro": "/ro.html", "/docs": "/docs.html", "/stats": "/stats.html" };
const placeholders = (text) => (text.match(/\{\w+\}/g) || []).sort();

test("the Romanian page is generated from the current markup", () => {
  execFileSync(process.execPath, ["scripts/build_pages.mjs", "--check"], { cwd: root, stdio: "pipe" });
});

test("every string used by the scripts has a Romanian translation, and none is left over", () => {
  const source = scripts.filter((name) => name !== "stats.js").map((name) => read(`public/js/${name}`)).join("\n");
  const used = new Set();
  for (const [, call] of source.matchAll(/\bt\(((?:[^()]|\((?:[^()]|\([^()]*\))*\))*)\)/g)) {
    for (const [, text] of call.matchAll(/"((?:[^"\\]|\\.)+)"/g)) used.add(text);
  }
  // Tables whose sentences reach t() through a variable.
  for (const table of ["serverErrors", "awardNames", "emotes", "modeNames", "teamNames", "eventNames", "eventRules", "eventSummaries", "styleNames", "coachSteps", "nameErrors"]) {
    const block = source.match(new RegExp(`const ${table} = [\\s\\S]*?;\\n`))?.[0];
    assert.ok(block, `${table} moved`);
    for (const [, value, text] of block.matchAll(/: "([^"]+)"|"([A-Z][^"]+)"/g)) used.add(value || text);
  }
  for (const item of achievements) used.add(item.title).add(item.text);
  for (let i = 0; i < 400; i++) for (const challenge of challengesFor(dayKey(new Date(2027, 0, i)))) used.add(challenge.text);
  for (const skin of skins) used.add(skin);
  const server = read("src/World.cpp") + read("src/GameRules.hpp");
  for (const [, name] of server.matchAll(/World\("\w+", "([^"]+)"/g)) used.add(name);
  for (const [, name] of server.matchAll(/"(Team \w+)"/g)) used.add(name);
  const ignored = /^[a-z]*$/; // Values compared inside a call, such as a mode id.
  assert.deepEqual([...used].filter((text) => !(text in romanian) && !ignored.test(text)), []);
  assert.deepEqual(Object.keys(romanian).filter((text) => !used.has(text) && !source.includes(JSON.stringify(text))), []);
  for (const [english, translated] of Object.entries(romanian)) assert.deepEqual(placeholders(translated), placeholders(english), english);
});

test("pages, manifest and service worker reference files that exist", () => {
  const check = (reference, from) => {
    const path = reference.split(/[?#]/)[0];
    if (path) assert.ok(exists(`public${routes[path] || path}`), `${from} references ${reference}`);
  };
  for (const page of pages) {
    const html = read(`public/${page}`);
    for (const [, reference] of html.matchAll(/(?:href|src)="(\/[^"]*)"/g)) check(reference, page);
    for (const [, reference] of html.matchAll(/https:\/\/vix\.micutu\.com(\/[^"<\s]*)/g)) if (reference !== "/ws") check(reference, page);
  }
  const manifest = JSON.parse(read("public/manifest.json"));
  for (const { src } of [...manifest.icons, ...manifest.shortcuts.flatMap((shortcut) => shortcut.icons)]) check(src, "manifest.json");
  for (const [, path] of read("public/sw.js").matchAll(/"(\/[^"]+\.\w+)"/g)) check(path, "sw.js");
  for (const [, path] of read("public/styles.css").matchAll(/url\("([^"]+)"\)/g)) check(path, "styles.css");
  for (const name of scripts) for (const [, path] of read(`public/js/${name}`).matchAll(/(?:from|import\()\s*"\.\/([^"]+)"/g)) assert.ok(exists(`public/js/${path}`), `${name} imports ${path}`);
});

test("scripts only look up elements that the page contains, and ids are unique", () => {
  for (const [page, names] of [["index.html", scripts.filter((name) => name !== "stats.js")], ["stats.html", ["stats.js"]]]) {
    const ids = [...read(`public/${page}`).matchAll(/\sid="([^"]+)"/g)].map(([, id]) => id);
    assert.equal(ids.length, new Set(ids).size, `${page} repeats an id`);
    for (const name of names) for (const [, id] of read(`public/js/${name}`).matchAll(/\$\("([^"]+)"\)/g)) assert.ok(ids.includes(id), `${name} needs #${id}`);
  }
});

test("indexable pages carry complete and consistent metadata", () => {
  const titles = new Set();
  for (const page of pages) {
    const html = read(`public/${page}`);
    const attribute = (pattern) => html.match(pattern)?.[1];
    const title = attribute(/<title>([^<]+)<\/title>/);
    assert.ok(title && title.length <= 80 && !titles.has(title), `${page} title`);
    titles.add(title);
    assert.equal((html.match(/<h1[\s>]/g) || []).length, 1, `${page} h1`);
    if (/name="robots" content="noindex/.test(html)) continue;
    const description = attribute(/<meta name="description" content="([^"]+)"/);
    assert.ok(description?.length >= 70 && description.length <= 180, `${page} description has ${description?.length} characters`);
    const canonical = attribute(/<link rel="canonical" href="([^"]+)"/);
    assert.ok(canonical && html.includes(`<meta property="og:url" content="${canonical}">`), `${page} canonical`);
    assert.ok(read("public/sitemap.xml").includes(`<loc>${canonical}</loc>`), `${page} is missing from the sitemap`);
    for (const [, block] of html.matchAll(/<script type="application\/ld\+json">([\s\S]*?)<\/script>/g)) JSON.parse(block);
  }
});
