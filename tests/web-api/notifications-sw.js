self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (e) => e.waitUntil(clients.claim()));
self.addEventListener("notificationclick", (e) => {
  e.notification.close();
  e.waitUntil(clients.matchAll().then((all) => { for (const c of all) c.postMessage("notificationclick in the worker: " + e.notification.title); }));
});
