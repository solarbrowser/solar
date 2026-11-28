// new Notification (https://notifications.spec.whatwg.org/): the browser shows it with the system's notifications, if the origin was allowed (permission and requestPermission are
// permissions.js's), and says what became of it. registration.showNotification comes here too (serviceworker.js). Without the native (the tests' programs, workers) the stub stays.
(() => {
  "use strict";
  const post = globalThis.__solarNotify;
  delete globalThis.__solarNotify;
  if (typeof post !== "function" || typeof document === "undefined") return;

  const state = new WeakMap();
  const read = (notification, name) => {
    const s = state.get(notification);
    if (!s) throw new TypeError("Illegal invocation");
    return s[name];
  };

  class Notification extends EventTarget {
    constructor(title, options) {
      if (arguments.length === 0) throw new TypeError("Failed to construct 'Notification': 1 argument required, but only 0 present.");
      const o = options || {};
      if (o.actions && Array.from(o.actions).length) throw new TypeError("Failed to construct 'Notification': Actions are only supported for persistent notifications shown using ServiceWorkerRegistration.showNotification().");
      super();
      const s = {
        title: String(title), body: o.body === undefined ? "" : String(o.body), tag: o.tag === undefined ? "" : String(o.tag),
        icon: o.icon === undefined ? "" : new URL(String(o.icon), document.baseURI).href, dir: o.dir || "auto", lang: o.lang === undefined ? "" : String(o.lang),
        data: o.data === undefined ? null : structuredClone(o.data), silent: o.silent === undefined ? null : !!o.silent, requireInteraction: !!o.requireInteraction, number: 0,
      };
      state.set(this, s);
      if (Notification.permission !== "granted") { setTimeout(() => this.dispatchEvent(new Event("error")), 0); return; }
      s.number = post((what) => this.dispatchEvent(new Event(what, { cancelable: what === "click" })), 0, 0, s.title, s.body, s.tag);
    }
    get title() { return read(this, "title"); }
    get body() { return read(this, "body"); }
    get tag() { return read(this, "tag"); }
    get icon() { return read(this, "icon"); }
    get dir() { return read(this, "dir"); }
    get lang() { return read(this, "lang"); }
    get data() { return read(this, "data"); }
    get silent() { return read(this, "silent"); }
    get requireInteraction() { return read(this, "requireInteraction"); }
    close() { const number = read(this, "number"); if (number) post(null, 1, number, "", "", ""); }
    static get maxActions() { return 2; }
  }
  for (const name of ["click", "show", "error", "close"]) {
    const slot = Symbol("on" + name);
    Object.defineProperty(Notification.prototype, "on" + name, {
      get() { return this[slot] || null; },
      set(f) {
        if (this[slot] === undefined) this.addEventListener(name, (e) => { if (typeof this[slot] === "function") this[slot](e); });
        this[slot] = typeof f === "function" ? f : null;
      },
      enumerable: true, configurable: true,
    });
  }
  Object.defineProperty(Notification.prototype, Symbol.toStringTag, { value: "Notification", configurable: true });
  Object.defineProperty(globalThis, "Notification", { value: Notification, writable: true, configurable: true });
})();
