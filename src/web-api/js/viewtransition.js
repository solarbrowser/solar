// document.startViewTransition (https://drafts.csswg.org/css-view-transitions/) without the pictures and their animation: the change is made, and the transition is over as soon
// as it is, which is what a page that does not animate it sees as well.
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof Document !== "function" || "startViewTransition" in Document.prototype) return;

  const token = Symbol("viewtransition");
  const running = new WeakMap();  // document -> its transition
  class ViewTransition {
    #skip; #types;
    constructor(t, doc, update, types) {
      if (t !== token) throw new TypeError("Illegal constructor");
      let skipped = null;
      this.#types = new Set(types || []);
      let called, failed;
      this.updateCallbackDone = new Promise((resolve, reject) => { called = resolve; failed = reject; });
      this.ready = new Promise((resolve, reject) => {
        this.updateCallbackDone.then(() => (skipped ? reject(skipped) : resolve()), reject);
      });
      this.finished = new Promise((resolve, reject) => {
        this.updateCallbackDone.then(() => setTimeout(() => { if (running.get(doc) === this) running.delete(doc); resolve(); }, 0), reject);
      });
      // (A page need not listen to them.)
      for (const promise of [this.updateCallbackDone, this.ready, this.finished]) promise.catch(() => {});
      this.#skip = (why) => { if (!skipped) skipped = why; };
      setTimeout(() => {
        try {
          Promise.resolve(typeof update === "function" ? update() : undefined).then(() => called(), failed);
        } catch (e) { failed(e); }
      }, 0);
    }
    get types() { return this.#types; }
    skipTransition() { this.#skip(new DOMException("Transition was skipped", "AbortError")); }
  }
  Object.defineProperty(ViewTransition.prototype, Symbol.toStringTag, { value: "ViewTransition", configurable: true });
  Object.defineProperty(globalThis, "ViewTransition", { value: ViewTransition, writable: true, configurable: true });
  Object.defineProperty(Document.prototype, "startViewTransition", {
    value: function startViewTransition(options) {
      let update = options, types;
      if (options !== null && typeof options === "object") ({ update, types } = options);
      else if (options !== undefined && options !== null && typeof options !== "function") throw new TypeError("The update callback is not a function.");
      const before = running.get(this);
      if (before) before.skipTransition();
      const transition = new ViewTransition(token, this, update, types);
      running.set(this, transition);
      return transition;
    },
    writable: true, enumerable: true, configurable: true,
  });
})();
