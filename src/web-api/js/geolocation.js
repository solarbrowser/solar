// navigator.geolocation (https://w3c.github.io/geolocation/): the user is asked for the origin (permissions.js), and the position is the browser's, from the system's location service
// (include/solar/gui/Location.h). Where there is no browser to ask (the tests' programs) the stub of the window script stays: denied.
(() => {
  "use strict";
  const position = globalThis.__solarPosition;
  if (typeof position !== "function" || typeof document === "undefined") return;

  const token = Symbol("geolocation");
  const make = (Interface, values) => {
    const made = Object.create(Interface.prototype);
    for (const [name, value] of Object.entries(values)) Object.defineProperty(made, name, { value, enumerable: true });
    return made;
  };
  class Geolocation {
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); }
  }
  class GeolocationPosition { constructor() { throw new TypeError("Illegal constructor"); } toJSON() { return { coords: this.coords.toJSON(), timestamp: this.timestamp }; } }
  class GeolocationCoordinates { constructor() { throw new TypeError("Illegal constructor"); } toJSON() { return { ...this }; } }
  class GeolocationPositionError { constructor() { throw new TypeError("Illegal constructor"); } }
  for (const [name, value] of [["PERMISSION_DENIED", 1], ["POSITION_UNAVAILABLE", 2], ["TIMEOUT", 3]]) {
    Object.defineProperty(GeolocationPositionError, name, { value, enumerable: true });
    Object.defineProperty(GeolocationPositionError.prototype, name, { value, enumerable: true });
  }
  const errorOf = (code, message) => make(GeolocationPositionError, { code, message });

  // One position: asked for, and told to `success` or `failure` once.
  const locate = (success, failure, options) => {
    let over = false, timer = 0;
    const fail = (code, message) => {
      if (over) return;
      over = true;
      clearTimeout(timer);
      if (typeof failure === "function") failure(errorOf(code, message));
    };
    if (!isSecureContext) { setTimeout(() => fail(1, "Only secure origins are allowed."), 0); return; }
    const permissions = globalThis.__solarPermissions;
    Promise.resolve(permissions ? permissions.request("geolocation") : "denied").then((state) => {
      if (state !== "granted") { fail(1, "User denied Geolocation"); return; }
      // (The time to answer in runs from when the user has allowed it.)
      const timeout = options && options.timeout !== undefined ? Math.max(0, Number(options.timeout) || 0) : Infinity;
      if (timeout !== Infinity) timer = setTimeout(() => fail(3, "Timeout expired"), timeout);
      position((text, ok) => {
        const parts = String(text).split(" ");
        if (!ok) { fail(Number(parts[0]) || 2, parts.slice(1).join(" ")); return; }
        if (over) return;
        over = true;
        clearTimeout(timer);
        const coords = make(GeolocationCoordinates, { latitude: Number(parts[0]), longitude: Number(parts[1]), accuracy: Number(parts[2]), altitude: null, altitudeAccuracy: null, heading: null, speed: null });
        success(make(GeolocationPosition, { coords, timestamp: Date.now() }));
      });
    });
  };

  const watches = new Map();
  let nextWatch = 1;
  const required = (success, name) => {
    if (typeof success !== "function") throw new TypeError(`Failed to execute '${name}' on 'Geolocation': The callback provided as parameter 1 is not a function.`);
  };
  Object.assign(Geolocation.prototype, {
    getCurrentPosition(success, failure, options) {
      required(success, "getCurrentPosition");
      locate(success, failure, options);
    },
    // (Asked again every few seconds; `success` hears of it when the place has changed.)
    watchPosition(success, failure, options) {
      required(success, "watchPosition");
      const id = nextWatch++;
      let last = "";
      const again = () => {
        if (!watches.has(id)) return;
        locate((found) => {
          if (!watches.has(id)) return;
          const now = found.coords.latitude + " " + found.coords.longitude;
          watches.set(id, setTimeout(again, 15000));
          if (now !== last) { last = now; success(found); }
        }, (error) => {
          if (!watches.has(id)) return;
          if (error.code !== 1) watches.set(id, setTimeout(again, 15000));
          if (typeof failure === "function") failure(error);
        }, options);
      };
      watches.set(id, 0);
      again();
      return id;
    },
    clearWatch(id) {
      clearTimeout(watches.get(id));
      watches.delete(id);
    },
  });

  for (const Interface of [Geolocation, GeolocationPosition, GeolocationCoordinates, GeolocationPositionError]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
  const geolocation = new Geolocation(token);
  Object.defineProperty(navigator, "geolocation", { value: geolocation, enumerable: true, configurable: true });
})();
