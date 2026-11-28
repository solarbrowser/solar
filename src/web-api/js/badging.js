// The Badging API (https://w3c.github.io/badging/): a page's count for its application's icon. There is no installed application to badge, so what is set is accepted and shown nowhere.
(() => {
  "use strict";
  if (typeof navigator !== "object" || !navigator || !isSecureContext) return;
  const proto = typeof Navigator === "function" ? Navigator.prototype : typeof WorkerNavigator === "function" ? WorkerNavigator.prototype : null;
  if (!proto || "setAppBadge" in proto) return;
  const members = {
    setAppBadge(contents) {
      if (contents !== undefined) {
        const count = Number(contents);
        if (!Number.isFinite(count) || count < 0 || count > Number.MAX_SAFE_INTEGER) return Promise.reject(new TypeError("The count must be a number from 0."));
      }
      return Promise.resolve();
    },
    clearAppBadge() { return Promise.resolve(); },
  };
  for (const [name, value] of Object.entries(members)) Object.defineProperty(proto, name, { value, writable: true, enumerable: true, configurable: true });
})();
