// Event interfaces a page can construct and is told of, with the members their dictionaries give.
(() => {
  "use strict";
  if (typeof Event !== "function") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const make = (name, members, parent = Event) => {
    if (name in globalThis) return;
    const values = new WeakMap();
    const C = { [name]: class extends parent {
      constructor(type, init = {}) {
        super(type, init);
        const kept = {};
        for (const [member, fallback] of Object.entries(members)) kept[member] = init && init[member] !== undefined ? init[member] : fallback;
        values.set(this, kept);
      }
    } }[name];
    for (const member of Object.keys(members)) Object.defineProperty(C.prototype, member, { get() { return values.get(this)[member]; }, enumerable: true, configurable: true });
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
  };
  make("TrackEvent", { track: null });
  make("MediaStreamTrackEvent", { track: null });
  make("ClipboardChangeEvent", { types: Object.freeze([]), changeId: 0 });
  make("PageRevealEvent", { viewTransition: null });
  make("PageSwapEvent", { viewTransition: null, activation: null });
  make("SecurityPolicyViolationEvent", { documentURI: "", referrer: "", blockedURI: "", violatedDirective: "", effectiveDirective: "", originalPolicy: "", sourceFile: "", sample: "", disposition: "enforce", statusCode: 0, lineNumber: 0, columnNumber: 0 });

  // Touch and TouchList, which a script may make (https://w3c.github.io/touch-events/).
  if (!("Touch" in globalThis)) {
    const touches = new WeakMap();
    const members = { identifier: 0, target: null, clientX: 0, clientY: 0, screenX: 0, screenY: 0, pageX: 0, pageY: 0, radiusX: 0, radiusY: 0, rotationAngle: 0, force: 0 };
    class Touch {
      constructor(init) {
        if (!init || init.identifier === undefined || !init.target) throw new TypeError("Failed to construct 'Touch': required members identifier and target are missing.");
        const kept = {};
        for (const [member, fallback] of Object.entries(members)) kept[member] = init[member] !== undefined ? init[member] : fallback;
        touches.set(this, kept);
      }
    }
    for (const member of Object.keys(members)) Object.defineProperty(Touch.prototype, member, { get() { return touches.get(this)[member]; }, enumerable: true, configurable: true });
    class TouchList { constructor() { throw new TypeError("Illegal constructor"); } item(i) { return this[i >>> 0] || null; } }
    define(TouchList.prototype, Symbol.iterator, Array.prototype[Symbol.iterator]);
    for (const [name, C] of [["Touch", Touch], ["TouchList", TouchList]]) {
      Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
      define(globalThis, name, C);
    }
  }
  if (!("DOMError" in globalThis)) {
    class DOMError {
      #name; #message;
      constructor(name, message = "") { this.#name = String(name); this.#message = String(message); }
      get name() { return this.#name; }
      get message() { return this.#message; }
    }
    Object.defineProperty(DOMError.prototype, Symbol.toStringTag, { value: "DOMError", configurable: true });
    define(globalThis, "DOMError", DOMError);
  }

  // What enumerateDevices gives is a MediaDeviceInfo, and an InputDeviceInfo for a camera or microphone.
  const devices = typeof navigator === "object" && navigator.mediaDevices;
  if (devices && typeof devices.enumerateDevices === "function" && !("MediaDeviceInfo" in globalThis)) {
    const infos = new WeakMap();
    class MediaDeviceInfo {
      constructor() { throw new TypeError("Illegal constructor"); }
      get deviceId() { return infos.get(this).deviceId; }
      get kind() { return infos.get(this).kind; }
      get label() { return infos.get(this).label; }
      get groupId() { return infos.get(this).groupId; }
      toJSON() { return { deviceId: this.deviceId, kind: this.kind, label: this.label, groupId: this.groupId }; }
    }
    class InputDeviceInfo extends MediaDeviceInfo { getCapabilities() { return this.deviceId ? { deviceId: this.deviceId, groupId: this.groupId } : {}; } }
    for (const [name, C] of [["MediaDeviceInfo", MediaDeviceInfo], ["InputDeviceInfo", InputDeviceInfo]]) {
      Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
      define(globalThis, name, C);
    }
    const proto = Object.getPrototypeOf(devices);
    const target = Object.prototype.hasOwnProperty.call(devices, "enumerateDevices") ? devices : proto;
    const enumerate = devices.enumerateDevices;
    define(target, "enumerateDevices", { enumerateDevices() {
      return enumerate.call(this).then((list) => list.map((d) => {
        const info = Object.create((d.kind === "audiooutput" ? MediaDeviceInfo : InputDeviceInfo).prototype);
        infos.set(info, { deviceId: d.deviceId, kind: d.kind, label: d.label, groupId: d.groupId });
        return info;
      }));
    } }.enumerateDevices);
  }
})();
