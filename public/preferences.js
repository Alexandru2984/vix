(() => {
  "use strict";
  function storage(kind) {
    const fallback = new Map();
    return {
      getItem(key) {
        if (fallback.has(key)) return fallback.get(key);
        try { return window[kind].getItem(key); }
        catch { return null; }
      },
      setItem(key, value) {
        fallback.set(key, String(value));
        try { window[kind].setItem(key, String(value)); } catch {}
      },
      removeItem(key) {
        fallback.set(key, null);
        try { window[kind].removeItem(key); } catch {}
      }
    };
  }
  window.VixStorage = { local: storage("localStorage"), session: storage("sessionStorage") };
})();
