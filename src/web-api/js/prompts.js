// alert, confirm and prompt, which the browser shows in its interface (the page waits), and the natives that ask it about permissions for permissions.js. Where there is no
// interface (the tests' programs) there are no natives, and the stubs of the window script stay: nothing is shown and a confirm is declined.
(() => {
  "use strict";
  const dialog = globalThis.__solarDialog;
  const printAsked = globalThis.__solarPrint;
  delete globalThis.__solarPrint;
  // (geolocation.js has taken __solarPosition; a worker, which has no geolocation, is not left with it.)
  delete globalThis.__solarPosition;
  // (The window script takes __solarPickFiles.)
  if (typeof document === "undefined") for (const name of ["__solarPickFiles", "__solarClipboardWrite", "__solarClipboardRead", "__solarOpenWindow", "__solarWindowOpen", "__solarWindowOpener", "__solarWindowAct", "__solarWindowListen", "__solarCameraOpen", "__solarCameraList", "__solarCameraShow", "__solarCameraSize", "__solarCameraClose", "__solarMicOpen", "__solarMicEnable", "__solarRecordCan", "__solarRecordStart", "__solarRecord", "__solarNotify", "__solarWakeLock", "__solarCookie", "__solarStorage", "__solarStorageListen", "__solarPrint", "__solarPip", "__solarPipRegister", "__solarDrm"]) delete globalThis[name];
  delete globalThis.__solarDialog;
  if (typeof dialog !== "function" || typeof document === "undefined") return;  // (a worker has none)
  const define = (name, value) => Object.defineProperty(globalThis, name, { value, writable: true, enumerable: true, configurable: true });
  define("alert", function alert(...message) { dialog(0, message.length ? String(message[0]) : "", ""); });
  define("confirm", function confirm(message = "") { return dialog(1, String(message), "") !== null; });
  define("prompt", function prompt(message = "", value = "") { return dialog(2, String(message), String(value)); });
  // (The page is printed once the script that asked is done: src/gui/Print.cpp.)
  if (typeof printAsked === "function") define("print", function print() { printAsked(); });
})();
