// Every event interface of a worker says its own name to Object.prototype.toString, as in a window.
(() => {
  "use strict";
  for (const name of Object.getOwnPropertyNames(globalThis)) {
    if (!name.endsWith("Event")) continue;
    const descriptor = Object.getOwnPropertyDescriptor(globalThis, name);
    const C = descriptor && descriptor.value;
    if (typeof C === "function" && C.prototype && !Object.prototype.hasOwnProperty.call(C.prototype, Symbol.toStringTag)) Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
  }
})();
