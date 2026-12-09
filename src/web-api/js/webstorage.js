// localStorage and sessionStorage (https://html.spec.whatwg.org/multipage/webstorage.html), over what the program keeps (__solarStorage). Without it (a worker, a program with no
// storage) what the window script has stays: items that last as long as the document.
(() => {
  "use strict";
  const markTrusted = globalThis.__solarMarkTrusted;  // (an event the program makes is the browser's own: isTrusted)
  const trusted = (event) => { if (markTrusted) markTrusted(event); return event; };
  const native = globalThis.__solarStorage, listen = globalThis.__solarStorageListen;
  delete globalThis.__solarStorage;
  delete globalThis.__solarStorageListen;
  if (typeof native !== "function" || typeof window === "undefined" || typeof location !== "object") return;

  // (An about: document is of its creator's origin; a file's pages share one area.)
  const here = () => {
    if (location.protocol === "file:") return "file://";
    if (location.origin !== "null" && location.protocol !== "about:") return location.origin;
    return self.origin;
  };
  const origin = here();

  const areas = new WeakMap();  // storage object -> true for the session's
  const of = (storage) => {
    const session = areas.get(storage);
    if (session === undefined) throw new TypeError("Illegal invocation");
    if (origin === "null") throw new DOMException("The document is sandboxed or has an opaque origin.", "SecurityError");
    return session;
  };
  const ask = (storage, op, a, b) => native(of(storage), origin, op, a, b, document.URL);
  const required = (given, needed, name) => {
    if (given < needed) throw new TypeError("Failed to execute '" + name + "' on 'Storage': " + needed + " argument" + (needed > 1 ? "s" : "") + " required, but only " + given + " present.");
  };

  class Storage {
    constructor() { throw new TypeError("Illegal constructor"); }
    get length() { return ask(this, 0); }
    key(index) { required(arguments.length, 1, "key"); return ask(this, 1, index >>> 0); }
    getItem(key) { required(arguments.length, 1, "getItem"); return ask(this, 2, `${key}`); }
    setItem(key, value) {
      required(arguments.length, 2, "setItem");
      const name = `${key}`, text = `${value}`;
      if (!ask(this, 3, name, text)) throw new DOMException("Setting the value of '" + name + "' exceeded the quota.", "QuotaExceededError");
    }
    removeItem(key) { required(arguments.length, 1, "removeItem"); ask(this, 4, `${key}`); }
    clear() { ask(this, 5); }
  }
  for (const name of ["length", "key", "getItem", "setItem", "removeItem", "clear"]) Object.defineProperty(Storage.prototype, name, { enumerable: true });
  Object.defineProperty(Storage.prototype, Symbol.toStringTag, { value: "Storage", configurable: true });

  // The items are named properties of the object as well (an item never hides what the object has already).
  const named = (target, key) => typeof key === "string" && !(key in target);
  const make = (session) => {
    const target = Object.create(Storage.prototype);
    const proxy = new Proxy(target, {
      get(object, key, receiver) {
        if (named(object, key)) {
          const value = ask(proxy, 2, key);
          return value === null ? undefined : value;
        }
        return Reflect.get(object, key, receiver);
      },
      set(object, key, value, receiver) {
        if (typeof key !== "string" || receiver !== proxy) return Reflect.set(object, key, value, receiver);
        proxy.setItem(key, value);
        return true;
      },
      defineProperty(object, key, descriptor) {
        if (typeof key !== "string") return Reflect.defineProperty(object, key, descriptor);
        if (!("value" in descriptor) && !("writable" in descriptor)) return false;
        proxy.setItem(key, descriptor.value);
        return true;
      },
      deleteProperty(object, key) {
        if (named(object, key) && ask(proxy, 2, key) !== null) { ask(proxy, 4, key); return true; }
        return Reflect.deleteProperty(object, key);
      },
      has(object, key) { return key in object || (typeof key === "string" && ask(proxy, 2, key) !== null); },
      ownKeys(object) {
        const own = Reflect.ownKeys(object);
        return [...ask(proxy, 6).filter((key) => !(key in object)), ...own];
      },
      getOwnPropertyDescriptor(object, key) {
        if (named(object, key)) {
          const value = ask(proxy, 2, key);
          return value === null ? undefined : { value, writable: true, enumerable: true, configurable: true };
        }
        return Reflect.getOwnPropertyDescriptor(object, key);
      },
      preventExtensions() { return false; },
    });
    areas.set(proxy, session);
    return proxy;
  };

  const local = make(false), session = make(true);
  const guarded = (storage) => () => { of(storage); return storage; };
  Object.defineProperty(globalThis, "Storage", { value: Storage, writable: true, configurable: true });
  Object.defineProperty(globalThis, "localStorage", { get: guarded(local), set: undefined, enumerable: true, configurable: true });
  Object.defineProperty(globalThis, "sessionStorage", { get: guarded(session), set: undefined, enumerable: true, configurable: true });
  // (Not an about: document: the one a frame starts with stays listening after the frame has gone elsewhere, and a page would be told twice.)
  if (origin !== "null" && location.protocol !== "about:") {
    listen(origin, (isSession, key, oldValue, newValue, url) => {
      setTimeout(() => {
        window.dispatchEvent(trusted(new StorageEvent("storage", { key, oldValue, newValue, url, storageArea: isSession ? session : local })));
      }, 0);
    });
  }
})();
