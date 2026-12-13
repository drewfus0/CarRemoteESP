// Service worker: makes the page installable and shows notifications on Android, where a page
// can't create them directly. No offline caching yet.
self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (e) => e.waitUntil(self.clients.claim()));

// Tapping a notification opens (or focuses) the main page.
self.addEventListener("notificationclick", (e) => {
  e.notification.close();
  e.waitUntil((async () => {
    const all = await self.clients.matchAll({ type: "window", includeUncontrolled: true });
    const page = all.find((c) => new URL(c.url).pathname.endsWith("/") || c.url.includes("index.html"));
    if (page) return page.focus();
    return self.clients.openWindow("./");
  })());
});
