// CloseWatcher (https://html.spec.whatwg.org/multipage/interaction.html#the-closewatcher-interface): what is closed by the platform's close request (Escape).
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof EventTarget !== "function") return;
  const active = [];  // oldest first
  const modals = () => [...document.querySelectorAll("dialog[data-solar-modal]")];

  class CloseWatcher extends EventTarget {
    #destroyed = false; #closing = false; #handlers = { cancel: null, close: null }; #under;
    constructor(options = {}) {
      super();
      this.#under = new Set(modals());
      const signal = options && options.signal;
      if (signal && signal.aborted) { this.#destroyed = true; return; }
      if (signal) signal.addEventListener("abort", () => this.destroy(), { once: true });
      active.push(this);
      for (const type of ["cancel", "close"]) this.addEventListener(type, (event) => { const handler = this.#handlers[type]; if (handler) handler.call(this, event); });
    }
    get oncancel() { return this.#handlers.cancel; }
    set oncancel(v) { this.#handlers.cancel = typeof v === "function" ? v : null; }
    get onclose() { return this.#handlers.close; }
    set onclose(v) { this.#handlers.close = typeof v === "function" ? v : null; }
    requestClose() {
      if (this.#destroyed || this.#closing) return;
      this.#closing = true;
      try { if (!this.dispatchEvent(new Event("cancel", { cancelable: true }))) return; } finally { this.#closing = false; }
      this.close();
    }
    close() {
      if (this.#destroyed) return;
      this.destroy();
      this.dispatchEvent(new Event("close"));
    }
    destroy() {
      this.#destroyed = true;
      const at = active.indexOf(this);
      if (at >= 0) active.splice(at, 1);
    }
    // (A modal dialog opened since the watcher was made is above it, and the key is the dialog's.)
    static topFor(open) { const top = active[active.length - 1]; return top && open.every((d) => top.#under.has(d)) ? top : null; }
  }
  const topFor = CloseWatcher.topFor;
  delete CloseWatcher.topFor;
  Object.defineProperty(CloseWatcher.prototype, Symbol.toStringTag, { value: "CloseWatcher", configurable: true });
  Object.defineProperty(globalThis, "CloseWatcher", { value: CloseWatcher, writable: true, enumerable: false, configurable: true });
  document.addEventListener("keydown", (event) => {
    if (event.key !== "Escape" || event.defaultPrevented) return;
    const watcher = topFor.call(CloseWatcher, modals());
    if (!watcher) return;
    event.preventDefault();
    watcher.requestClose();
  });
})();
