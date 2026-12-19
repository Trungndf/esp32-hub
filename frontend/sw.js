// Service worker của app Hub Tắm (PWA): cache giao diện để mở nhanh, nhận thông báo đẩy (Web Push).
const CACHE = 'hubtam-v4';
const SHELL = ['/app.html', '/manifest.webmanifest', '/icons/icon-192.png', '/icons/badge-96.png'];

self.addEventListener('install', e => {
  e.waitUntil(caches.open(CACHE).then(c => c.addAll(SHELL)).then(() => self.skipWaiting()));
});

self.addEventListener('activate', e => {
  e.waitUntil(caches.keys()
    .then(keys => Promise.all(keys.filter(k => k !== CACHE).map(k => caches.delete(k))))
    .then(() => self.clients.claim()));
});

// Chỉ cache giao diện app; dữ liệu /api và /ws luôn lấy trực tiếp từ máy chủ.
self.addEventListener('fetch', e => {
  const url = new URL(e.request.url);
  if (e.request.method !== 'GET' || url.origin !== location.origin || !SHELL.includes(url.pathname)) return;
  e.respondWith(fetch(e.request)
    .then(r => { const copy = r.clone(); caches.open(CACHE).then(c => c.put(e.request, copy)); return r; })
    .catch(() => caches.match(e.request)));   // mất mạng: mở bản đã lưu
});

self.addEventListener('push', e => {
  let d = {};
  try { d = e.data ? e.data.json() : {}; } catch { d = { title: 'Hub Tắm', body: e.data && e.data.text() }; }
  e.waitUntil(self.registration.showNotification(d.title || 'Hub Tắm', {
    body: d.body || '',
    icon: '/icons/icon-192.png',
    badge: '/icons/badge-96.png',
    tag: d.id ? 'n' + d.id : undefined,
    renotify: !!d.id,
    requireInteraction: d.kind === 'stall_fail',
    data: { url: d.url || '/app.html#thong-bao' },
  }));
});

self.addEventListener('notificationclick', e => {
  e.notification.close();
  const url = new URL(e.notification.data && e.notification.data.url || '/app.html', location.origin).href;
  e.waitUntil(self.clients.matchAll({ type: 'window', includeUncontrolled: true }).then(list => {
    for (const c of list) if (c.url.startsWith(location.origin + '/app.html')) { c.navigate(url); return c.focus(); }
    return self.clients.openWindow(url);
  }));
});
