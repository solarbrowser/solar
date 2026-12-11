// The Navigation API (https://html.spec.whatwg.org/multipage/nav-history-apis.html#navigation-api) over this document's history entries: window.navigation, the navigate event
// and its intercept(). history.js (the window script) tells of pushState, replaceState, fragment navigations and traversals.
(() => {
  "use strict";
  const history_ = globalThis.__solarHistory;
  delete globalThis.__solarHistory;
  if (!history_ || typeof document === "undefined") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const token = Symbol("navigation");
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  const uuid = () => crypto.randomUUID ? crypto.randomUUID() : "xxxxxxxx-xxxx-4xxx-8xxx-xxxxxxxxxxxx".replace(/x/g, () => Math.floor(Math.random() * 16).toString(16));
  const clone = (value) => (value === undefined ? undefined : structuredClone(value));
  const raw = history_.entries;
  const keyOf = (entry) => entry.key || (entry.key = uuid());

  const entryObjects = new WeakMap();  // an entry of the history -> NavigationHistoryEntry
  class NavigationHistoryEntry extends EventTarget {
    #entry; #id = uuid(); ondispose = null;
    constructor(t, entry) { super(); if (t !== token) illegal(); this.#entry = entry; }
    get url() { return this.#entry.url; }
    get key() { return keyOf(this.#entry); }
    get id() { return this.#id; }
    get index() { return raw.indexOf(this.#entry); }
    get sameDocument() { return true; }
    getState() { return clone(this.#entry.navigationState); }
  }
  const objectFor = (entry) => {
    let object = entryObjects.get(entry);
    if (!object) entryObjects.set(entry, (object = new NavigationHistoryEntry(token, entry)));
    return object;
  };

  class NavigationDestination {
    #init;
    constructor(t, init) { if (t !== token) illegal(); this.#init = init; }
    get url() { return this.#init.url; }
    get key() { return this.#init.key || ""; }
    get id() { return this.#init.id || ""; }
    get index() { return this.#init.index === undefined ? -1 : this.#init.index; }
    get sameDocument() { return this.#init.sameDocument; }
    getState() { return clone(this.#init.state); }
  }

  class NavigationCurrentEntryChangeEvent extends Event {
    #type; #from;
    constructor(type, init) {
      if (!init || !init.from) throw new TypeError("Failed to construct 'NavigationCurrentEntryChangeEvent': required member from is undefined.");
      super(type, init);
      this.#type = init.navigationType || null;
      this.#from = init.from;
    }
    get navigationType() { return this.#type; }
    get from() { return this.#from; }
  }

  const events = new WeakMap();  // NavigateEvent -> its state
  class NavigateEvent extends Event {
    constructor(type, init) {
      if (!init || !init.destination || !init.signal) throw new TypeError("Failed to construct 'NavigateEvent': required members are missing.");
      super(type, init);
      events.set(this, { init, handlers: [], intercepted: false, scrolled: false, scroll: "after-transition" });
    }
    intercept(options = {}) {
      const s = events.get(this);
      if (!this.canIntercept) throw new DOMException("A navigation with URL '" + this.destination.url + "' cannot be intercepted.", "SecurityError");
      if (this.eventPhase === 0) throw new DOMException("intercept() may only be called while the navigate event is being dispatched.", "InvalidStateError");
      s.intercepted = true;
      if (options.handler) s.handlers.push(options.handler);
      if (options.scroll) s.scroll = options.scroll;
    }
    scroll() {
      const s = events.get(this);
      if (!s.intercepted || s.scrolled) throw new DOMException("scroll() cannot be called now.", "InvalidStateError");
      s.scrolled = true;
      scrollFor(this.destination.url);
    }
  }
  for (const name of ["navigationType", "destination", "canIntercept", "userInitiated", "hashChange", "signal", "formData", "downloadRequest", "info", "hasUAVisualTransition", "sourceElement"]) {
    const fallback = { navigationType: "push", canIntercept: false, userInitiated: false, hashChange: false, formData: null, downloadRequest: null, info: undefined, hasUAVisualTransition: false, sourceElement: null }[name];
    Object.defineProperty(NavigateEvent.prototype, name, { get() { const v = events.get(this).init[name]; return v === undefined ? fallback : v; }, enumerable: true, configurable: true });
  }

  const scrollFor = (url) => {
    const at = url.indexOf("#");
    const named = at < 0 ? null : document.getElementById(decodeURIComponent(url.slice(at + 1)));
    if (named) named.scrollIntoView(); else scrollTo(0, 0);
  };

  let current = null, ongoing = null, transition = null, watching = false;
  class NavigationTransition {
    #type; #from; #finished;
    constructor(t, type, from, finished) { if (t !== token) illegal(); this.#type = type; this.#from = from; this.#finished = finished; }
    get navigationType() { return this.#type; }
    get from() { return this.#from; }
    get finished() { return this.#finished; }
  }
  class NavigationActivation {
    #entry;
    constructor(t, entry) { if (t !== token) illegal(); this.#entry = entry; }
    get entry() { return this.#entry; }
    get from() { return null; }
    get navigationType() { return "push"; }
  }

  class Navigation extends EventTarget {
    #activation;
    constructor(t) { super(); if (t !== token) illegal(); }
    entries() { return raw.map(objectFor); }
    get currentEntry() { return objectFor(raw[history_.index()]); }
    get transition() { return transition; }
    get activation() { return this.#activation || (this.#activation = new NavigationActivation(token, objectFor(raw[0]))); }
    get canGoBack() { return history_.index() > 0; }
    get canGoForward() { return history_.index() < raw.length - 1; }
    updateCurrentEntry(options) {
      if (!options || !("state" in options)) throw new TypeError("Failed to execute 'updateCurrentEntry' on 'Navigation': required member state is undefined.");
      raw[history_.index()].navigationState = clone(options.state);
      this.dispatchEvent(new NavigationCurrentEntryChangeEvent("currententrychange", { from: this.currentEntry }));
    }
    navigate(url, options = {}) {
      let target;
      try { target = new URL(String(url), document.baseURI).href; } catch (e) { return refuse("Invalid URL '" + url + "'.", "SyntaxError"); }
      const replace = options.history === "replace";
      const state = clone(options.state);
      const here = new URL(document.URL), there = new URL(target);
      const sameOrigin = here.origin === there.origin;
      const hashOnly = sameOrigin && target.includes("#") && target.split("#")[0] === document.URL.split("#")[0];
      const run = go(replace ? "replace" : "push", target, { state, info: options.info, hashChange: hashOnly, canIntercept: sameOrigin, user: false });
      if (run === false) return refuse("Navigation was aborted.", "AbortError");
      if (run.intercepted) { history_.commit(replace, target); raw[history_.index()].navigationState = state; run.done(); return run.result; }
      if (hashOnly) { quiet(() => history_.fragmentNavigate(target, replace)); raw[history_.index()].navigationState = state; run.done(); return run.result; }
      if (replace) location.replace(target); else location.assign(target);
      return run.result;
    }
    reload(options = {}) {
      const run = go("reload", document.URL, { state: options.state === undefined ? raw[history_.index()].navigationState : options.state, info: options.info, canIntercept: true });
      if (run === false) return refuse("Navigation was aborted.", "AbortError");
      if (run.intercepted) run.done(); else location.reload();
      return run.result;
    }
    traverseTo(key, options = {}) {
      const at = raw.findIndex((e) => keyOf(e) === String(key));
      if (at < 0) return refuse("Invalid key", "InvalidStateError");
      return traverse(at, options);
    }
    back(options = {}) { return this.canGoBack ? traverse(history_.index() - 1, options) : refuse("Cannot go back", "InvalidStateError"); }
    forward(options = {}) { return this.canGoForward ? traverse(history_.index() + 1, options) : refuse("Cannot go forward", "InvalidStateError"); }
  }
  const refuse = (message, name) => {
    const rejected = Promise.reject(new DOMException(message, name));
    rejected.catch(() => {});
    return { committed: rejected, finished: rejected };
  };
  const waiting = new Map();  // index -> resolver of a traversal asked through the API
  const traverse = (to, options) => {
    const delta = to - history_.index();
    if (!delta) { const done = Promise.resolve(current_()); return { committed: done, finished: done }; }
    let resolve;
    const result = new Promise((r) => { resolve = r; });
    waiting.set(to, { resolve, info: options.info });
    history.go(delta);
    return { committed: result, finished: result };
  };
  const current_ = () => navigation.currentEntry;

  let muted = false;
  const quiet = (work) => { muted = true; try { work(); } finally { muted = false; } };

  // The navigate event of one navigation: false when a listener refuses it; else what finishes it once the entry is the new one.
  const go = (type, url, details) => {
    if (ongoing) { ongoing.abort(new DOMException("Navigation was aborted.", "AbortError")); ongoing = null; }
    const controller = new AbortController();
    const from = current_();
    const index = details.index === undefined ? (type === "push" ? history_.index() + 1 : history_.index()) : details.index;
    const destination = new NavigationDestination(token, { url, state: details.state, sameDocument: true, index: type === "traverse" || type === "reload" ? index : -1, key: type === "traverse" ? keyOf(raw[index]) : "" });
    const event = new NavigateEvent("navigate", {
      navigationType: type, destination, signal: controller.signal, cancelable: type !== "traverse", canIntercept: details.canIntercept !== false, hashChange: !!details.hashChange,
      userInitiated: !!details.user, info: details.info, sourceElement: details.source || null,
    });
    let committed, finished, failCommit, fail;
    const result = { committed: new Promise((r, j) => { committed = r; failCommit = j; }), finished: new Promise((r, j) => { finished = r; fail = j; }) };
    result.committed.catch(() => {}); result.finished.catch(() => {});
    if (!navigation.dispatchEvent(event)) {
      const error = new DOMException("Navigation was aborted.", "AbortError");
      controller.abort(error); failCommit(error); fail(error);
      navigation.dispatchEvent(new ErrorEvent("navigateerror", { error, message: error.message }));
      return false;
    }
    const s = events.get(event);
    const done = () => {
      const entry = current_();
      committed(entry);
      navigation.dispatchEvent(new NavigationCurrentEntryChangeEvent("currententrychange", { from, navigationType: type }));
      ongoing = controller;
      if (s.intercepted) transition = new NavigationTransition(token, type, from, result.finished);
      let handled;
      try { handled = Promise.all(s.handlers.map((handler) => handler())); } catch (e) { handled = Promise.reject(e); }
      handled.then(() => {
        if (controller.signal.aborted) throw controller.signal.reason;
        if (s.intercepted && !s.scrolled && s.scroll !== "manual" && type !== "traverse" && type !== "reload") scrollFor(url);
        transition = null; ongoing = null;
        finished(entry);
        navigation.dispatchEvent(new Event("navigatesuccess"));
      }).catch((error) => {
        transition = null;
        fail(error);
        navigation.dispatchEvent(new ErrorEvent("navigateerror", { error, message: String(error && error.message || error) }));
      });
    };
    return { intercepted: s.intercepted, done, result };
  };

  history_.watch((type, url, state, hashChange, index) => {
    if (muted) return null;
    const asked = type === "traverse" ? waiting.get(index) : null;
    if (asked) waiting.delete(index);
    const entry = type === "traverse" ? raw[index] : null;
    const run = go(type, url, { state: entry ? entry.navigationState : undefined, hashChange, canIntercept: true, index, info: asked ? asked.info : undefined });
    if (run === false) return false;
    return () => {
      run.done();
      if (asked) asked.resolve(current_());
    };
  });

  // A followed link is a navigation the page hears of, where it listens for it.
  const followed = (event) => {
    if (event.defaultPrevented || event.button !== 0 || event.ctrlKey || event.metaKey || event.shiftKey || event.altKey) return;
    const link = event.composedPath().find((n) => n instanceof HTMLAnchorElement || (typeof HTMLAreaElement === "function" && n instanceof HTMLAreaElement));
    if (!link || !link.hasAttribute("href") || link.hasAttribute("download")) return;
    const target = (link.getAttribute("target") || "").toLowerCase();
    if (target && target !== "_self") return;
    const url = link.href;
    if (new URL(url).origin !== new URL(document.URL).origin) return;
    const hashOnly = url.includes("#") && url.split("#")[0] === document.URL.split("#")[0];
    if (hashOnly) return;  // (the fragment navigation tells of itself)
    const run = go("push", url, { user: event.isTrusted, canIntercept: true, source: link });
    if (run === false) { event.preventDefault(); return; }
    if (!run.intercepted) return;
    event.preventDefault();
    history_.commit(false, url);
    run.done();
  };
  const listen = () => { if (!watching) { watching = true; addEventListener("click", followed); } };
  define(Navigation.prototype, "addEventListener", { addEventListener(type, ...rest) { if (type === "navigate") listen(); return EventTarget.prototype.addEventListener.call(this, type, ...rest); } }.addEventListener);
  for (const type of ["navigate", "navigatesuccess", "navigateerror", "currententrychange"]) {
    const handlers = new WeakMap();
    Object.defineProperty(Navigation.prototype, "on" + type, {
      get() { return handlers.get(this) || null; },
      set(value) {
        if (!handlers.has(this)) EventTarget.prototype.addEventListener.call(this, type, (event) => { const h = handlers.get(this); if (h && h.call(this, event) === false) event.preventDefault(); });
        handlers.set(this, typeof value === "function" ? value : null);
        if (type === "navigate") listen();
      },
      enumerable: true, configurable: true,
    });
  }

  for (const [name, C] of [["Navigation", Navigation], ["NavigationHistoryEntry", NavigationHistoryEntry], ["NavigationDestination", NavigationDestination], ["NavigateEvent", NavigateEvent],
    ["NavigationCurrentEntryChangeEvent", NavigationCurrentEntryChangeEvent], ["NavigationTransition", NavigationTransition], ["NavigationActivation", NavigationActivation]]) {
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
  }
  const navigation = new Navigation(token);
  Object.defineProperty(globalThis, "navigation", { get() { return navigation; }, set(v) { Object.defineProperty(this, "navigation", { value: v, writable: true, enumerable: true, configurable: true }); }, enumerable: true, configurable: true });
})();
