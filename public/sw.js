// The game needs a live connection, so nothing playable is cached. This worker
// only keeps a branded page for the moments without one.
const cacheName = "vix-arena-offline-v1";
const offlineAssets = ["/offline.html", "/styles.css", "/fonts/archivo-latin.woff2", "/icons/icon.svg"];

self.addEventListener("install", (event) => {
  event.waitUntil(caches.open(cacheName).then((cache) => cache.addAll(offlineAssets)).then(() => self.skipWaiting()));
});

self.addEventListener("activate", (event) => {
  event.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(keys.filter((key) => key.startsWith("vix-arena-") && key !== cacheName).map((key) => caches.delete(key))))
      .then(() => self.clients.claim())
  );
});

self.addEventListener("fetch", (event) => {
  const { request } = event;
  const url = new URL(request.url);
  if (request.method !== "GET" || url.origin !== self.location.origin) return;
  if (request.mode === "navigate") event.respondWith(fetch(request).catch(() => caches.match("/offline.html")));
  else if (offlineAssets.includes(url.pathname) && !url.search) event.respondWith(fetch(request).catch(() => caches.match(url.pathname)));
});
