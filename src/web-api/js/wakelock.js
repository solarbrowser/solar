// Screen Wake Lock (https://w3c.github.io/screen-wake-lock/): while a page that is shown holds one, the window keeps the screen from being blanked (__solarWakeLock tells the
// browser; the tests' programs have none and keep the rest). A page that is hidden loses what it holds.
(() => {
  "use strict";
  const tell = globalThis.__solarWakeLock;
  delete globalThis.__solarWakeLock;
  if (typeof document === "undefined" || typeof navigator === "undefined" || !isSecureContext || typeof globalThis.WakeLock === "function") return;

  const token = Symbol("wakelock");
  const held = new Set();
  const update = () => { if (typeof tell === "function") tell(held.size > 0); };

  class WakeLockSentinel extends EventTarget {
    #released = false; #onrelease = null;
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); super(); }
    get released() { return this.#released; }
    get type() { return "screen"; }
    get onrelease() { return this.#onrelease; }
    set onrelease(f) {
      if (!this.#onrelease) this.addEventListener("release", (e) => { if (this.#onrelease) this.#onrelease(e); });
      this.#onrelease = typeof f === "function" ? f : null;
    }
    release() {
      if (!this.#released) {
        this.#released = true;
        held.delete(this);
        update();
        this.dispatchEvent(new Event("release"));
      }
      return Promise.resolve();
    }
  }

  class WakeLock {
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); }
    request(type = "screen") {
      if (String(type) !== "screen") return Promise.reject(new TypeError("Failed to execute 'request' on 'WakeLock': The provided value '" + type + "' is not a valid enum value of type WakeLockType."));
      const refused = (why) => Promise.reject(new DOMException("Failed to execute 'request' on 'WakeLock': " + why, "NotAllowedError"));
      if (document.defaultView === null) return refused("the document is not fully active.");
      if (document.visibilityState === "hidden") return refused("the page is not visible.");
      const sentinel = new WakeLockSentinel(token);
      return Promise.resolve().then(() => {
        if (document.visibilityState === "hidden") return refused("the page is not visible.");
        held.add(sentinel);
        update();
        return sentinel;
      });
    }
  }

  document.addEventListener("visibilitychange", () => {
    if (document.visibilityState === "hidden") for (const sentinel of Array.from(held)) sentinel.release();
  });

  const lock = new WakeLock(token);
  Object.defineProperty(navigator, "wakeLock", { get: () => lock, enumerable: true, configurable: true });
  for (const Interface of [WakeLock, WakeLockSentinel]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
})();
