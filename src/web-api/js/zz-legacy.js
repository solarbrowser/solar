// What a window of a Chromium-compatible browser also has: older names for what is there under a newer one, the bar objects, and a few small interfaces.
(() => {
  "use strict";
  if (typeof window === "undefined" || typeof document === "undefined") return;
  const define = (target, name, value) => { if (!(name in target)) Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true }); };
  const accessor = (target, name, get) => { if (!(name in target)) Object.defineProperty(target, name, { get, set: undefined, enumerable: true, configurable: true }); };
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  const interfaceOf = (name, members) => {
    const C = { [name]: class { constructor() { illegal(); } } }[name];
    Object.defineProperties(C.prototype, Object.getOwnPropertyDescriptors(members));
    for (const key of Object.keys(members)) Object.defineProperty(C.prototype, key, { enumerable: true });
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
    return C;
  };

  // The bars of the window: shown in a window of the browser, not in one a script opened with features.
  const BarProp = interfaceOf("BarProp", { get visible() { return true; } });
  for (const name of ["locationbar", "menubar", "personalbar", "scrollbars", "statusbar", "toolbar"]) {
    const bar = Object.create(BarProp.prototype);
    accessor(globalThis, name, () => bar);
  }

  accessor(globalThis, "clientInformation", () => navigator);
  accessor(globalThis, "originAgentCluster", () => false);
  accessor(globalThis, "credentialless", () => false);
  accessor(globalThis, "offscreenBuffering", () => true);
  accessor(globalThis, "fence", () => null);

  // (The two methods of window.external have done nothing for years, in every browser.)
  const External = interfaceOf("External", { AddSearchProvider() {}, IsSearchProviderInstalled() {} });
  const external = Object.create(External.prototype);
  accessor(globalThis, "external", () => external);

  const StyleMedia = interfaceOf("StyleMedia", {
    get type() { return "screen"; },
    matchMedium(query) { return matchMedia(String(query)).matches; },
  });
  const styleMedia = Object.create(StyleMedia.prototype);
  accessor(globalThis, "styleMedia", () => styleMedia);

  define(globalThis, "captureEvents", function captureEvents() {});
  define(globalThis, "releaseEvents", function releaseEvents() {});
  define(Document.prototype, "captureEvents", function captureEvents() {});
  define(Document.prototype, "releaseEvents", function releaseEvents() {});
  define(Document.prototype, "clear", function clear() {});

  const alias = (name, original) => { if (typeof original === "function") define(globalThis, name, original); };
  alias("webkitURL", globalThis.URL);
  alias("webkitMediaStream", globalThis.MediaStream);
  alias("WebKitMutationObserver", globalThis.MutationObserver);
  alias("WebKitCSSMatrix", globalThis.DOMMatrix);
  alias("SVGMatrix", globalThis.DOMMatrix);
  alias("SVGPoint", globalThis.DOMPoint);
  alias("SVGRect", globalThis.DOMRect);
  alias("webkitRequestAnimationFrame", globalThis.requestAnimationFrame);
  alias("webkitCancelAnimationFrame", globalThis.cancelAnimationFrame);

  // window.find(string, caseSensitive, backwards, wrap): the next (or previous) place the text is, after the selection, is selected.
  define(globalThis, "find", function find(string, caseSensitive, backwards, wrap) {
    string = string === undefined ? "" : String(string);
    if (!string || !document.body) return false;
    const fold = (s) => (caseSensitive ? s : s.toLowerCase());
    const nodes = [];
    let text = "";
    const walker = document.createTreeWalker(document.body, 4);
    for (let node; (node = walker.nextNode());) {
      if (/^(SCRIPT|STYLE|NOSCRIPT|TEMPLATE|TEXTAREA)$/.test(node.parentNode.nodeName)) continue;
      nodes.push([node, text.length]);
      text += node.data;
    }
    const offsetOf = (container, offset) => { const hit = nodes.find(([node]) => node === container); return hit ? hit[1] + offset : null; };
    const selection = getSelection();
    let from = backwards ? text.length : 0;
    if (selection.rangeCount) {
      const range = selection.getRangeAt(0);
      const at = backwards ? offsetOf(range.startContainer, range.startOffset) : offsetOf(range.endContainer, range.endOffset);
      if (at !== null) from = at;
    }
    const haystack = fold(text), needle = fold(string);
    let at = backwards ? (from - needle.length < 0 ? -1 : haystack.lastIndexOf(needle, from - needle.length)) : haystack.indexOf(needle, from);
    if (at < 0 && wrap) at = backwards ? haystack.lastIndexOf(needle) : haystack.indexOf(needle);
    if (at < 0) return false;
    const boundary = (position, end) => {
      let i = nodes.length - 1;
      while (i > 0 && (end ? nodes[i][1] >= position : nodes[i][1] > position)) i--;
      return [nodes[i][0], position - nodes[i][1]];
    };
    const range = document.createRange();
    range.setStart(...boundary(at, false));
    range.setEnd(...boundary(at + needle.length, true));
    selection.removeAllRanges();
    selection.addRange(range);
    return true;
  });

  // DOMStringList, and location.ancestorOrigins which is one.
  const DOMStringList = interfaceOf("DOMStringList", {
    item(index) { const value = this[index >>> 0]; return value === undefined ? null : value; },
    contains(string) { return Array.prototype.indexOf.call(this, String(string)) >= 0; },
  });
  define(DOMStringList.prototype, Symbol.iterator, Array.prototype[Symbol.iterator]);
  const stringList = (strings) => {
    const list = Object.create(DOMStringList.prototype);
    strings.forEach((value, index) => Object.defineProperty(list, index, { value, enumerable: true }));
    Object.defineProperty(list, "length", { value: strings.length });
    return list;
  };
  if (typeof location === "object" && !("ancestorOrigins" in location)) {
    Object.defineProperty(location, "ancestorOrigins", {
      get() {
        const origins = [];
        // (A frame of another origin does not tell its address: its origin is what a referrer or a message would, so it is left "null".)
        for (let w = window; w !== w.parent; w = w.parent) {
          try { origins.push(w.parent.location.origin); } catch (e) { origins.push("null"); }
        }
        return stringList(origins);
      },
      enumerable: true,
      configurable: true,
    });
  }
})();
