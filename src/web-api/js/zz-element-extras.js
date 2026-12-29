// Reflection and small members of elements and documents: the ARIA attributes (https://w3c.github.io/aria/#idl-interface), what SVG and MathML elements share with HTML ones
// (focus, blur, dataset, tabIndex...), and a few attributes of the document.
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof Element !== "function") return;
  const add = (proto, name, descriptor) => { if (proto && !Object.getOwnPropertyDescriptor(proto, name)) Object.defineProperty(proto, name, { enumerable: true, configurable: true, ...descriptor }); };

  // aria-* attributes as strings.
  const attributeOf = (name) => "aria-" + name.slice(4).toLowerCase();
  const strings = ["role", "ariaBrailleLabel", "ariaBrailleRoleDescription", "ariaColIndexText", "ariaRowIndexText"];
  for (const name of strings) {
    const attribute = name === "role" ? "role" : attributeOf(name);
    add(Element.prototype, name, {
      get() { return this.getAttribute(attribute); },
      set(value) { if (value === null || value === undefined) this.removeAttribute(attribute); else this.setAttribute(attribute, String(value)); },
    });
  }
  // The ones that name other elements: by what was set, or the ids the attribute lists.
  const references = new WeakMap();
  const resolve = (element, attribute) => {
    const root = element.getRootNode();
    return (element.getAttribute(attribute) || "").split(/\s+/).filter(Boolean).map((id) => (typeof root.getElementById === "function" ? root.getElementById(id) : null)).filter(Boolean);
  };
  const explicit = (element, name) => references.get(element)?.[name];
  const remember = (element, name, value) => { let all = references.get(element); if (!all) references.set(element, (all = {})); all[name] = value; };
  for (const [name, attribute, single] of [["ariaActiveDescendantElement", "aria-activedescendant", true], ["ariaActionsElements", "aria-actions"], ["ariaControlsElements", "aria-controls"], ["ariaDescribedByElements", "aria-describedby"],
    ["ariaDetailsElements", "aria-details"], ["ariaErrorMessageElements", "aria-errormessage"], ["ariaFlowToElements", "aria-flowto"], ["ariaLabelledByElements", "aria-labelledby"]]) {
    add(Element.prototype, name, {
      get() {
        const set = explicit(this, name);
        if (set && this.getAttribute(attribute) === "") return single ? set[0] : Object.freeze(set.slice());
        if (!this.hasAttribute(attribute)) return null;
        const found = resolve(this, attribute);
        return single ? found[0] || null : Object.freeze(found);
      },
      set(value) {
        if (value === null || value === undefined) { remember(this, name, undefined); this.removeAttribute(attribute); return; }
        const list = single ? [value] : [...value];
        if (!list.every((e) => e instanceof Element)) throw new TypeError("Failed to set the '" + name + "' property: The provided value is not of type 'Element'.");
        remember(this, name, list);
        this.setAttribute(attribute, "");
      },
    });
  }

  // (The foreign elements have what an HTML element does about focus and data.)
  for (const type of ["SVGElement", "MathMLElement"]) {
    const proto = globalThis[type] && globalThis[type].prototype;
    for (const name of ["focus", "blur", "dataset", "autofocus", "nonce", "tabIndex"]) {
      const source = Object.getOwnPropertyDescriptor(HTMLElement.prototype, name);
      if (source) add(proto, name, source);
    }
  }
  if (typeof SVGElement === "function") {
    add(SVGElement.prototype, "ownerSVGElement", { get() { for (let p = this.parentNode; p; p = p.parentNode) if (p instanceof SVGSVGElement) return p; return null; } });
    add(SVGElement.prototype, "viewportElement", { get() { for (let p = this.parentNode; p; p = p.parentNode) if (p instanceof SVGSVGElement || p.localName === "symbol") return p; return null; } });
  }

  const loaded = new Date();
  const pad = (n) => String(n).padStart(2, "0");
  // (The time the file says it was changed is the server's to say, which a script has no header to read from here: the time of the load, as a browser does where it has none.)
  add(Document.prototype, "lastModified", { get() { return pad(loaded.getMonth() + 1) + "/" + pad(loaded.getDate()) + "/" + loaded.getFullYear() + " " + pad(loaded.getHours()) + ":" + pad(loaded.getMinutes()) + ":" + pad(loaded.getSeconds()); } });
  add(Document.prototype, "rootElement", { get() { const root = this.documentElement; return typeof SVGSVGElement === "function" && root instanceof SVGSVGElement ? root : null; } });
  add(Document.prototype, "wasDiscarded", { get() { return false; } });
  add(Document.prototype, "prerendering", { get() { return false; } });
  add(Document.prototype, "fullscreen", { get() { return !!this.fullscreenElement; } });
  // (No third-party storage is held back in this browser but by site: a frame has the access it has.)
  add(Document.prototype, "hasStorageAccess", { value: function hasStorageAccess() { return Promise.resolve(true); }, writable: true });
  add(Document.prototype, "requestStorageAccess", { value: function requestStorageAccess() { return Promise.resolve(); }, writable: true });

  // The older members of events.
  if (typeof UIEvent === "function") {
    add(UIEvent.prototype, "which", { get() {
      if (this instanceof MouseEvent) return /^(mousedown|mouseup|click|dblclick|auxclick|contextmenu|pointerdown|pointerup)$/.test(this.type) || this.buttons ? this.button + 1 : 0;
      return this instanceof KeyboardEvent ? this.keyCode || this.charCode : 0;
    } });
  }
  if (typeof MouseEvent === "function") {
    add(MouseEvent.prototype, "layerX", { get() { return this.offsetX; } });
    add(MouseEvent.prototype, "layerY", { get() { return this.offsetY; } });
    add(MouseEvent.prototype, "fromElement", { get() { return /out|leave/.test(this.type) ? this.target : this.relatedTarget; } });
    add(MouseEvent.prototype, "toElement", { get() { return /out|leave/.test(this.type) ? this.relatedTarget : this.target; } });
  }
  if (typeof File === "function") add(File.prototype, "lastModifiedDate", { get() { return new Date(this.lastModified); } });

  // Every event interface says its own name (Object.prototype.toString).
  // (One whose file a window runs when it is first used is said when it is there: looking at it here ran the file at every window.)
  const lazy = globalThis.__solarLazy;
  for (const name of Object.getOwnPropertyNames(globalThis)) {
    if (!name.endsWith("Event")) continue;
    const tag = () => {
      const C = Object.getOwnPropertyDescriptor(globalThis, name)?.value;
      if (typeof C === "function" && C.prototype && !Object.prototype.hasOwnProperty.call(C.prototype, Symbol.toStringTag)) Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    };
    if (lazy && typeof lazy.waiting === "function" && lazy.waiting(name)) lazy.whenThere(name, tag);
    else tag();
  }

  // Selection's older names, and getComposedRanges.
  if (typeof Selection === "function") {
    for (const [name, source] of [["baseNode", "anchorNode"], ["baseOffset", "anchorOffset"], ["extentNode", "focusNode"], ["extentOffset", "focusOffset"]]) add(Selection.prototype, name, { get() { return this[source]; } });
    add(Selection.prototype, "getComposedRanges", { value: function getComposedRanges() {
      return Array.from({ length: this.rangeCount }, (_, i) => {
        const r = this.getRangeAt(i);
        return new StaticRange({ startContainer: r.startContainer, startOffset: r.startOffset, endContainer: r.endContainer, endOffset: r.endOffset });
      });
    }, writable: true });
  }
})();
