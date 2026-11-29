const CACHE_VERSION = "vix-arena-pwa-journey-20261129b";
const STATIC_CACHE = `${CACHE_VERSION}-static`;
const STATIC_ASSETS = [
  "/styles.css?v=journey-20261129b",
  "/app.js?v=journey-20261129b",
  "/preferences.js?v=journey-20261129b",
  "/experience.js?v=journey-20261129b",
  "/offline.html",
  "/manifest.json",
  "/icons/icon.svg",
  "/icons/maskable.svg"
];
const STATIC_URLS = new Set(STATIC_ASSETS.map((asset) => new URL(asset, self.location.origin).href));

self.addEventListener("install", (event) => {
  event.waitUntil(
    caches.open(STATIC_CACHE)
      .then((cache) => cache.addAll(STATIC_ASSETS))
      .then(() => self.skipWaiting())
  );
});

self.addEventListener("activate", (event) => {
  event.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(keys
        .filter((key) => key.startsWith("vix-arena-pwa-") && key !== STATIC_CACHE)
        .map((key) => caches.delete(key))))
      .then(() => self.clients.claim())
  );
});

self.addEventListener("fetch", (event) => {
  const request = event.request;
  const url = new URL(request.url);

  if (request.method !== "GET" || url.origin !== self.location.origin) return;
  if (url.pathname === "/ws" || url.pathname.startsWith("/api/") || url.pathname === "/health" || url.pathname === "/ready" || url.pathname === "/metrics") return;

  if (request.mode === "navigate") {
    event.respondWith(fetch(request).catch(() => caches.match("/offline.html")));
    return;
  }
  // Exact asset URLs bound the cache even when visitors request arbitrary
  // query strings or future same-origin endpoints containing personal data.
  if (!STATIC_URLS.has(url.href)) return;
  event.respondWith(
    caches.match(request).then((cached) => {
      if (cached) return cached;
      return fetch(request).then(async (response) => {
        if (!response || response.status !== 200 || response.type !== "basic") return response;
        const copy = response.clone();
        const cache = await caches.open(STATIC_CACHE);
        await cache.put(request, copy);
        return response;
      });
    })
  );
});
