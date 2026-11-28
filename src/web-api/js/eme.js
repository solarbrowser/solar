// Encrypted Media Extensions (https://w3c.github.io/encrypted-media/): there is no decryption module -- Solar has no Widevine license -- so every key system is refused. A page
// that asks for a commercial one and then plays nothing has the browser say why (__solarDrm).
(() => {
  "use strict";
  const tell = globalThis.__solarDrm;
  delete globalThis.__solarDrm;
  if (typeof document === "undefined" || typeof navigator === "undefined" || !isSecureContext || "requestMediaKeySystemAccess" in Navigator.prototype) return;

  let looking = false;
  // (Sites ask what there is before they know they will need it: a video that plays without it a little later means they did not.)
  const noticed = () => {
    if (looking || typeof tell !== "function") return;
    looking = true;
    setTimeout(() => {
      for (const media of document.querySelectorAll("video, audio")) if (!media.paused && media.currentTime > 0) return;
      tell();
    }, 5000);
  };

  Object.defineProperty(Navigator.prototype, "requestMediaKeySystemAccess", {
    value: function requestMediaKeySystemAccess(keySystem, supportedConfigurations) {
      return new Promise((resolve, reject) => {
        if (arguments.length < 2) throw new TypeError("Failed to execute 'requestMediaKeySystemAccess' on 'Navigator': 2 arguments required.");
        const system = `${keySystem}`;
        if (system === "") throw new TypeError("The keySystem parameter is empty.");
        if (!Array.from(supportedConfigurations).length) throw new TypeError("The supportedConfigurations parameter is empty.");
        if (/widevine|playready|\.fps|fairplay/i.test(system)) noticed();
        reject(new DOMException("Unsupported keySystem or supportedConfigurations.", "NotSupportedError"));
      });
    },
    writable: true, enumerable: true, configurable: true,
  });

  if (typeof HTMLMediaElement === "function" && !("mediaKeys" in HTMLMediaElement.prototype)) {
    Object.defineProperty(HTMLMediaElement.prototype, "mediaKeys", { get() { return null; }, enumerable: true, configurable: true });
    Object.defineProperty(HTMLMediaElement.prototype, "setMediaKeys", {
      value: function setMediaKeys(keys) { return keys === null ? Promise.resolve() : Promise.reject(new DOMException("There are no media keys.", "NotSupportedError")); },
      writable: true, enumerable: true, configurable: true,
    });
  }
})();
