// navigator.sendBeacon (https://w3c.github.io/beacon/): a POST the page does not wait for, which outlives it.
(() => {
  "use strict";
  if (typeof navigator === "undefined" || typeof fetch !== "function") return;
  const QUOTA = 65536;
  const size = (data) => {
    if (typeof data === "string") return new TextEncoder().encode(data).length;
    if (typeof Blob === "function" && data instanceof Blob) return data.size;
    if (ArrayBuffer.isView(data) || data instanceof ArrayBuffer) return data.byteLength;
    return data instanceof URLSearchParams ? String(data).length : 0;
  };
  const target = typeof Navigator === "function" ? Navigator.prototype : navigator;
  Object.defineProperty(target, "sendBeacon", {
    value: function sendBeacon(url, data) {
      const parsed = new URL(String(url), document.baseURI);
      if (parsed.protocol !== "http:" && parsed.protocol !== "https:") throw new TypeError("Failed to execute 'sendBeacon' on 'Navigator': Beacons are only supported over HTTP(S).");
      if (data !== undefined && data !== null && size(data) > QUOTA) return false;
      // (A beacon is sent without a preflight: what cannot go that way is not sent.)
      fetch(parsed.href, { method: "POST", body: data === undefined ? null : data, keepalive: true, credentials: "include", mode: "no-cors" }).catch(() => {});
      return true;
    },
    writable: true, enumerable: true, configurable: true,
  });
})();
