// alert, confirm and prompt, which the browser shows in its interface (the page waits), and the natives that ask it about permissions for permissions.js. Where there is no
// interface (the tests' programs) there are no natives, and the stubs of the window script stay: nothing is shown and a confirm is declined.
(() => {
  "use strict";
  const dialog = globalThis.__solarDialog;
  delete globalThis.__solarDialog;
  if (typeof dialog !== "function" || typeof document === "undefined") return;  // (a worker has none)
  const define = (name, value) => Object.defineProperty(globalThis, name, { value, writable: true, enumerable: true, configurable: true });
  define("alert", function alert(...message) { dialog(0, message.length ? String(message[0]) : "", ""); });
  define("confirm", function confirm(message = "") { return dialog(1, String(message), "") !== null; });
  define("prompt", function prompt(message = "", value = "") { return dialog(2, String(message), String(value)); });
})();
