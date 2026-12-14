// Inkternity web reader: offline cache. The export writes this file with its own
// build id, so every new export gets a fresh cache and the old one is dropped.
// Whatever the reader has seen is kept; "Save for offline" in the player's
// settings fetches the rest (the list is files.json).
const BUILD = '{{BUILD}}';
const CACHE = 'ink-' + BUILD;
const SHELL = ['./', 'index.html', 'player.js', 'scene.json', 'manifest.webmanifest'];

self.addEventListener('install', e => {
  e.waitUntil(caches.open(CACHE).then(c => c.addAll(SHELL)).then(() => self.skipWaiting()));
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
    const hit = await cache.match(req, { ignoreSearch: req.mode === 'navigate' });
    if (hit) return hit;
    try {
      const res = await fetch(req);
      // Only whole, successful answers are kept (a partial audio answer is not).
      if (res.status === 200 && !req.headers.has('range')) cache.put(req, res.clone());
      return res;
    } catch (err) {
      if (req.mode === 'navigate') { const page = await cache.match('index.html'); if (page) return page; }
      throw err;
    }
  }));
});
