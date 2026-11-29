const { test } = require("node:test");
const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { runInNewContext } = require("node:vm");

const source = readFileSync(new URL("../public/preferences.js", `file://${__filename}`), "utf8");
test("quota failure still replaces and removes an existing reconnect token", () => {
  const backend = { getItem: () => "expired-token", setItem() { throw new Error("quota"); }, removeItem() { throw new Error("blocked"); } };
  const window = { localStorage: backend, sessionStorage: backend };
  runInNewContext(source, { window });
  const storage = window.VixStorage.session;
  assert.equal(storage.getItem("resume"), "expired-token");
  storage.setItem("resume", "rotated-token");
  assert.equal(storage.getItem("resume"), "rotated-token");
  storage.removeItem("resume");
  assert.equal(storage.getItem("resume"), null);
});
test("blocked storage getters leave temporary preferences usable", () => {
  const window = {};
  for (const key of ["localStorage", "sessionStorage"]) Object.defineProperty(window, key, { get() { throw new Error("blocked"); } });
  runInNewContext(source, { window });
  const storage = window.VixStorage.local;
  assert.equal(storage.getItem("sound"), null);
  storage.setItem("sound", "on");
  assert.equal(storage.getItem("sound"), "on");
});
