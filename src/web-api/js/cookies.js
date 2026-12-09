// document.cookie (https://html.spec.whatwg.org/multipage/dom.html#dom-document-cookie) and the Cookie Store API (https://cookiestore.spec.whatwg.org/): both read and set the
// cookies the network sends, through __solarCookie. Without it (a worker, a program with no jar) what the window script has stays.
(() => {
  "use strict";
  const markTrusted = globalThis.__solarMarkTrusted;  // (an event the program makes is the browser's own: isTrusted)
  const trusted = (event) => { if (markTrusted) markTrusted(event); return event; };
  const native = globalThis.__solarCookie;
  delete globalThis.__solarCookie;
  if (typeof native !== "function" || typeof document === "undefined") return;

  // (An about: document has its creator's address for what it may read.)
  const address = () => (document.URL.startsWith("about:") ? document.baseURI : document.URL);
  const topOf = () => {
    try { return window.top.location.href.startsWith("about:") ? address() : window.top.location.href; } catch (e) { return "null:"; }
  };
  const read = () => native(address(), null, topOf());
  const write = (line) => native(address(), line, topOf());
  let changed = () => {};

  Object.defineProperty(Document.prototype, "cookie", { get() { return read(); }, set(value) { write(String(value)); changed(); }, enumerable: true, configurable: true });
  if (!isSecureContext || typeof globalThis.CookieStore === "function") return;

  const list = () => {
    const header = read();
    if (!header) return [];
    return header.split("; ").map((pair) => {
      const at = pair.indexOf("=");
      return at < 0 ? { name: "", value: pair } : { name: pair.slice(0, at), value: pair.slice(at + 1) };
    });
  };

  const fail = (why) => new TypeError(why);
  const text = (v) => String(v).toWellFormed();
  const forbidden = /[\u0000-\u0008\u000A-\u001F\u007F;]/;
  const trim = (s) => s.replace(/^[ \t]+|[ \t]+$/g, "");
  const size = (s) => new TextEncoder().encode(s).length;

  function domainAndPath(options) {
    let attributes = "";
    const host = new URL(address()).hostname;
    if (options.domain !== undefined && options.domain !== null) {
      const domain = text(options.domain);
      if (domain.startsWith(".")) throw fail("The cookie domain must not start with a dot.");
      const lower = domain.toLowerCase();
      if (host !== lower && !host.endsWith("." + lower)) throw fail("The cookie domain must be the document's host or a domain over it.");
      if (size(domain) > 1024 || forbidden.test(domain)) throw fail("A bad cookie domain.");
      attributes += "; Domain=" + domain;
    }
    let path = options.path === undefined ? "/" : text(options.path);
    if (path !== "") {
      if (!path.startsWith("/")) throw fail("The cookie path must start with a slash.");
      if (forbidden.test(path)) throw fail("A bad cookie path.");
      if (!path.endsWith("/") && options.path === undefined) path += "/";
      if (size(path) > 1024) throw fail("The cookie path is too long.");
      attributes += "; Path=" + path;
    }
    return { attributes, path };
  }

  // (The cookies of this API are Secure; a page that is a secure context without https -- one of the computer's own -- gets them without, or the jar would refuse them.)
  const secure = () => (new URL(address()).protocol === "https:" ? "; Secure" : "");

  function lineOf(options) {
    const name = trim(text(options.name)), value = trim(text(options.value));
    if (forbidden.test(name) || forbidden.test(value) || name.includes("=")) throw fail("A cookie name or value has a character it must not.");
    if (name === "") {
      if (value.includes("=")) throw fail("A cookie without a name cannot have '=' in its value.");
      if (value === "") throw fail("A cookie needs a name or a value.");
      if (/^__(host|secure|http|host-http)-/i.test(value)) throw fail("A cookie without a name cannot have a value that starts like that.");
    }
    if (size(name) + size(value) > 4096) throw fail("The cookie is too large.");
    if (/^__(http|host-http)-/i.test(name)) throw fail("Script cannot set a cookie with that prefix.");
    const { attributes, path } = domainAndPath(options);
    if (/^__host-/i.test(name) && ((options.domain !== undefined && options.domain !== null) || path !== "/")) throw fail("A __Host- cookie has no domain and the path '/'.");
    let line = (name === "" ? value : name + "=" + value) + secure() + attributes;
    if (options.maxAge !== undefined && options.expires !== undefined && options.expires !== null) throw fail("A cookie has expires or maxAge, not both.");
    if (options.maxAge !== undefined) line += "; Max-Age=" + Math.trunc(Number(options.maxAge));
    if (options.expires !== undefined && options.expires !== null) line += "; Expires=" + new Date(Number(options.expires)).toUTCString();
    const sameSite = options.sameSite === undefined ? "strict" : String(options.sameSite);
    if (!["strict", "lax", "none"].includes(sameSite)) throw fail("A bad sameSite value.");
    line += "; SameSite=" + sameSite;
    if (options.partitioned) line += "; Partitioned";
    return line;
  }

  // The name (and the address, which can only be the document's) a get is for.
  function query(args, required) {
    const [first] = args;
    if (first !== null && typeof first === "object") {
      if (first.url !== undefined) {
        const wanted = new URL(text(first.url), address());
        const here = new URL(address());
        wanted.hash = here.hash = "";
        if (wanted.href !== here.href) throw fail("The URL must be the document's.");
      }
      if (required && first.name === undefined && first.url === undefined) throw fail("get needs a name or a URL.");
      return first.name === undefined ? null : trim(text(first.name));
    }
    if (first === undefined) {
      if (required) throw fail("get needs a name or options.");
      return null;
    }
    return trim(text(first));
  }

  const token = Symbol("cookies");
  class CookieStore extends EventTarget {
    #onchange = null;
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); super(); }
    get(...args) { return later(() => { const name = query(args, true); return list().find((c) => name === null || c.name === name) || null; }); }
    getAll(...args) { return later(() => { const name = query(args, false); return list().filter((c) => name === null || c.name === name); }); }
    set(first, value) {
      return later(() => {
        if (first === undefined) throw fail("set needs a name and value, or options.");
        let options;
        if (first !== null && typeof first === "object") options = first;
        else {
          if (value === undefined) throw fail("set needs a value.");
          options = { name: first, value };
        }
        if (options.name === undefined || options.value === undefined) throw fail("set needs a name and a value.");
        write(lineOf(options));
        changed();
      });
    }
    delete(first) {
      return later(() => {
        if (first === undefined) throw fail("delete needs a name or options.");
        const options = first !== null && typeof first === "object" ? first : { name: first };
        if (options.name === undefined) throw fail("delete needs a name.");
        const name = trim(text(options.name));
        if (forbidden.test(name) || name.includes("=")) throw fail("A bad cookie name.");
        const { attributes, path } = domainAndPath(options);
        if (/^__host-/i.test(name) && (options.domain || path !== "/")) throw fail("A __Host- cookie has no domain and the path '/'.");
        write((name === "" ? "deleted" : name + "=deleted") + secure() + "; SameSite=Strict; Max-Age=0" + attributes + (options.partitioned ? "; Partitioned" : ""));
        changed();
      });
    }
    get onchange() { return this.#onchange; }
    set onchange(f) {
      if (!this.#onchange) this.addEventListener("change", (e) => { if (this.#onchange) this.#onchange(e); });
      this.#onchange = typeof f === "function" ? f : null;
      watch();
    }
    addEventListener(type, listener, options) {
      super.addEventListener(type, listener, options);
      if (type === "change") watch();
    }
  }
  // (Answered after the script that asked, in the order asked.)
  const later = (run) => new Promise((resolve, reject) => {
    try {
      const result = run();
      setTimeout(() => resolve(result), 0);
    } catch (e) { reject(e); }
  });

  class CookieChangeEvent extends Event {
    #changed; #deleted;
    constructor(type, init = {}) {
      super(type, init);
      this.#changed = Object.freeze(Array.from(init.changed || []));
      this.#deleted = Object.freeze(Array.from(init.deleted || []));
    }
    get changed() { return this.#changed; }
    get deleted() { return this.#deleted; }
  }

  // Changes are looked for: after what this page writes, and every second for what the network or another page does, once someone listens.
  let seen = null, timer = 0;
  const snapshot = () => new Map(list().map((c) => [c.name, c.value]));
  changed = () => {
    if (!seen) return;
    setTimeout(look, 0);
  };
  const look = () => {
    const now = snapshot();
    const set = [], gone = [];
    for (const [name, value] of now) if (seen.get(name) !== value) set.push({ name, value });
    for (const name of seen.keys()) if (!now.has(name)) gone.push({ name, value: undefined });
    seen = now;
    if (set.length || gone.length) store.dispatchEvent(trusted(new CookieChangeEvent("change", { changed: set, deleted: gone })));
  };
  const watch = () => {
    if (timer) return;
    seen = snapshot();
    timer = setInterval(look, 1000);
  };

  const store = new CookieStore(token);
  Object.defineProperty(globalThis, "cookieStore", { get: () => store, set: undefined, enumerable: true, configurable: true });
  for (const Interface of [CookieStore, CookieChangeEvent]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
})();
