// Browser storage may be blocked, full or cleared at any time. Values always
// work for the lifetime of the page and persist when the browser allows it.
function storage(kind) {
  const memory = new Map();
  return {
    getItem(key) {
      if (memory.has(key)) return memory.get(key);
      try { return globalThis[kind].getItem(key); } catch { return null; }
    },
    setItem(key, value) {
      memory.set(key, String(value));
      try { globalThis[kind].setItem(key, String(value)); } catch { /* memory copy remains */ }
    },
    removeItem(key) {
      memory.set(key, null);
      try { globalThis[kind].removeItem(key); } catch { /* memory copy remains */ }
    }
  };
}

export const local = storage("localStorage");
export const session = storage("sessionStorage");

export function readJson(store, key) {
  try {
    const value = JSON.parse(store.getItem(key) || "null");
    return value && typeof value === "object" ? value : null;
  } catch {
    return null;
  }
}
