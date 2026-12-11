// Small interfaces: the battery, the quota error, the color space of a video frame, the entry of the first time the page is visible.
(() => {
  "use strict";
  if (typeof document === "undefined") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const tag = (C, name) => Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
  const key = Symbol("make");
  const illegal = () => { throw new TypeError("Illegal constructor"); };

  // The battery of a machine that has none to say (a desktop): charging, full, and never to be discharged. The events are there for a battery that changes.
  if (typeof Navigator === "function" && !("BatteryManager" in globalThis)) {
    class BatteryManager extends EventTarget {
      constructor(t) { if (t !== key) illegal(); super(); }
      get charging() { return true; }
      get chargingTime() { return 0; }
      get dischargingTime() { return Infinity; }
      get level() { return 1; }
    }
    for (const type of ["chargingchange", "chargingtimechange", "dischargingtimechange", "levelchange"]) {
      const handlers = new WeakMap();
      Object.defineProperty(BatteryManager.prototype, "on" + type, {
        get() { return handlers.get(this) || null; },
        set(value) {
          if (!handlers.has(this)) EventTarget.prototype.addEventListener.call(this, type, (event) => { const h = handlers.get(this); if (h) h.call(this, event); });
          handlers.set(this, typeof value === "function" ? value : null);
        },
        enumerable: true, configurable: true,
      });
    }
    tag(BatteryManager, "BatteryManager");
    define(globalThis, "BatteryManager", BatteryManager);
    const battery = new BatteryManager(key);
    define(Navigator.prototype, "getBattery", function getBattery() { return Promise.resolve(battery); });
    Object.defineProperty(Navigator.prototype, "getBattery", { enumerable: true });
  }

  // QuotaExceededError (a DOMException that carries what was asked and what there is).
  if (!("QuotaExceededError" in globalThis)) {
    class QuotaExceededError extends DOMException {
      #quota; #requested;
      constructor(message = "", options = {}) {
        super(message, "QuotaExceededError");
        const quota = options.quota === undefined ? null : Number(options.quota), requested = options.requested === undefined ? null : Number(options.requested);
        if (quota !== null && quota < 0) throw new RangeError("Failed to construct 'QuotaExceededError': quota must not be negative.");
        if (requested !== null && requested < 0) throw new RangeError("Failed to construct 'QuotaExceededError': requested must not be negative.");
        this.#quota = quota; this.#requested = requested;
      }
      get quota() { return this.#quota; }
      get requested() { return this.#requested; }
    }
    tag(QuotaExceededError, "QuotaExceededError");
    define(globalThis, "QuotaExceededError", QuotaExceededError);
  }

  if (!("VideoColorSpace" in globalThis)) {
    const values = new WeakMap();
    const check = (value, allowed, member) => {
      if (value === undefined || value === null) return null;
      if (!allowed.includes(value)) throw new TypeError("Failed to construct 'VideoColorSpace': The provided value '" + value + "' is not a valid enum value of type VideoColorSpace" + member + ".");
      return value;
    };
    class VideoColorSpace {
      constructor(init = {}) {
        values.set(this, {
          primaries: check(init.primaries, ["bt709", "bt470bg", "smpte170m", "bt2020", "smpte432"], "Primaries"), transfer: check(init.transfer, ["bt709", "smpte170m", "iec61966-2-1", "linear", "pq", "hlg"], "Transfer"),
          matrix: check(init.matrix, ["rgb", "bt709", "bt470bg", "smpte170m", "bt2020-ncl"], "Matrix"), fullRange: init.fullRange === undefined || init.fullRange === null ? null : !!init.fullRange,
        });
      }
      toJSON() { return { ...values.get(this) }; }
    }
    for (const member of ["primaries", "transfer", "matrix", "fullRange"]) Object.defineProperty(VideoColorSpace.prototype, member, { get() { return values.get(this)[member]; }, enumerable: true, configurable: true });
    tag(VideoColorSpace, "VideoColorSpace");
    define(globalThis, "VideoColorSpace", VideoColorSpace);
  }

  // Notification's other members, which a notification carries from its options.
  if (typeof Notification === "function") {
    const wrapped = Notification;
    const carried = new WeakMap();
    const fields = { badge: "", image: "", renotify: false, timestamp: null, vibrate: [], actions: [] };
    const proto = wrapped.prototype;
    for (const [name, fallback] of Object.entries(fields)) {
      if (!Object.prototype.hasOwnProperty.call(proto, name)) Object.defineProperty(proto, name, { get() { const v = carried.get(this); return v && name in v ? v[name] : fallback; }, enumerable: true, configurable: true });
    }
    Object.defineProperty(proto, "actions", { get() { return Object.freeze([]); }, enumerable: true, configurable: true });
    const construct = (target, args) => {
      const made = Reflect.construct(wrapped, args, target);
      const o = args[1] || {};
      const stored = {
        badge: o.badge === undefined ? "" : new URL(String(o.badge), document.baseURI).href, image: o.image === undefined ? "" : new URL(String(o.image), document.baseURI).href, renotify: !!o.renotify,
        timestamp: o.timestamp === undefined ? Date.now() : Number(o.timestamp), vibrate: o.vibrate === undefined ? [] : Object.freeze([].concat(o.vibrate).map(Number)),
      };
      carried.set(made, stored);
      return made;
    };
    const replacement = new Proxy(wrapped, { construct(target, args, newTarget) { return construct(newTarget === replacement ? target : newTarget, args); } });
    define(globalThis, "Notification", replacement);
    Object.defineProperty(proto, "constructor", { value: replacement, writable: true, configurable: true });
  }

  // The first entry of the visibility timeline: the page was visible from the start.
  if (typeof PerformanceEntry === "function" && typeof performance === "object" && !("VisibilityStateEntry" in globalThis)) {
    class VisibilityStateEntry extends PerformanceEntry { constructor() { illegal(); } }
    tag(VisibilityStateEntry, "VisibilityStateEntry");
    define(globalThis, "VisibilityStateEntry", VisibilityStateEntry);
  }
})();
