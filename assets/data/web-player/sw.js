// Inkternity web reader: offline cache. The export writes this file with its own
// build id, so every new export gets a fresh cache and the old one is dropped.
// Whatever the reader has seen is kept; "Save for offline" in the player's
// settings fetches the rest (the list is files.json).
const BUILD = '{{BUILD}}';
const CACHE = 'ink-' + BUILD;
// The page asks for every file as "<file>?v=<build>", so nothing kept from another
// export can answer for this one. The page itself is always asked from the network
// first: a new export is seen at the next visit, not one visit late.
const V = '?v=' + BUILD;
const SHELL = ['./', 'player.js' + V, 'scene.json' + V, 'manifest.webmanifest'];

self.addEventListener('install', e => {
  // cache: 'reload' goes past the browser's own short-lived copy, which may be the last export's.
  e.waitUntil(caches.open(CACHE)
    .then(c => c.addAll(SHELL.map(u => new Request(u, { cache: 'reload' }))))
    .then(() => self.skipWaiting()));
});
self.addEventListener('activate', e => {
  e.waitUntil(caches.keys()
    .then(keys => Promise.all(keys.filter(k => k.startsWith('ink-') && k !== CACHE).map(k => caches.delete(k))))
    .then(() => self.clients.claim()));
});
self.addEventListener('fetch', e => {
  const req = e.request;
  if (req.method !== 'GET' || new URL(req.url).origin !== location.origin) return;
  e.respondWith(caches.open(CACHE).then(async cache => {
    if (req.mode === 'navigate') {
      try {
        const res = await fetch(req.url, { cache: 'no-cache' });
        if (res.status === 200) cache.put('./', res.clone());
        return res;
      } catch (err) {
        const page = await cache.match('./');
        if (page) return page;
        throw err;
      }
    }
    const hit = await cache.match(req);
    if (hit) return hit;
    const res = await fetch(req);
    // Only whole, successful answers are kept (a partial audio answer is not).
    if (res.status === 200 && !req.headers.has('range')) cache.put(req, res.clone());
    return res;
  }));
});
