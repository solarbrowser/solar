// What the user has allowed an origin to do. In a window the browser keeps it and asks the user (__solarPermission, __solarPermissionRequest); where there is no browser to ask (the tests' programs, whose
// harness writes decisions with __solarPermissions.set) it is one text for the origin ({"notifications":"granted", ...}). The Permissions API (storage.js), Notification and push use this.
(() => {
  "use strict";
  const read = globalThis.__solarKvRead, write = globalThis.__solarKvWrite;
  const asked = globalThis.__solarPermission, ask = globalThis.__solarPermissionRequest;
  delete globalThis.__solarPermission;
  delete globalThis.__solarPermissionRequest;
  const KEY = "permissions";
  const origin = () => (typeof location === "object" && location ? location.origin : "null");
  const all = () => {
    if (typeof read !== "function") return {};
    try { return JSON.parse(read(origin(), KEY) || "{}"); } catch (e) { return {}; }
  };
  const api = {
    // "granted", "denied" or "prompt".
    get(name) {
      const state = typeof asked === "function" ? asked(name) : all()[name];
      return state === "granted" || state === "denied" ? state : "prompt";
    },
    // Asks the user where nothing is decided: a promise of what it is then.
    request(name) {
      const state = api.get(name);
      if (state !== "prompt" || typeof ask !== "function") return Promise.resolve(state);
      return new Promise((resolve) => ask(name, resolve));
    },
    set(name, state) {
      if (typeof write !== "function") return false;
      const current = all();
      current[name] = state;
      return write(origin(), KEY, JSON.stringify(current));
    },
  };
  Object.defineProperty(globalThis, "__solarPermissions", { value: api, writable: true, configurable: true, enumerable: false });

  if (typeof Notification === "function") {
    const legacy = (state) => (state === "prompt" ? "default" : state);
    Object.defineProperty(Notification, "permission", { get() { return legacy(api.get("notifications")); }, configurable: true, enumerable: true });
    Object.defineProperty(Notification, "requestPermission", {
      value: function requestPermission(callback) {
        return api.request("notifications").then((answer) => {
          const state = legacy(answer);
          if (typeof callback === "function") callback(state);
          return state;
        });
      },
      writable: true, configurable: true, enumerable: true,
    });
  }
})();
