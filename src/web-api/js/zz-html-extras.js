// The members of HTML elements, the document and the window that other browsers have and this one lacked: the HTML Sanitizer and the setHTML family, caret positions,
// the state of editing commands, permissions policy, token lists of rel and controlsList, the attributes that reflect, and what the old names of Navigator say.
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof Element !== "function") return;
  const define = (target, name, value) => { if (target && !Object.prototype.hasOwnProperty.call(target, name)) Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true }); };
  const addMember = (target, name, descriptor) => { if (target && !Object.prototype.hasOwnProperty.call(target, name)) Object.defineProperty(target, name, { enumerable: true, configurable: true, ...descriptor }); };
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  const tag = (C, name) => Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
  const interfaceOf = (name, C) => { tag(C, name); Object.defineProperty(globalThis, name, { value: C, writable: true, enumerable: false, configurable: true }); return C; };

  // ---- attributes that reflect ----
  const reflect = (C, property, attribute, kind = "string") => {
    if (typeof C !== "function") return;
    const proto = C.prototype;
    if (kind === "bool") addMember(proto, property, { get() { return this.hasAttribute(attribute); }, set(value) { this.toggleAttribute(attribute, !!value); } });
    else addMember(proto, property, { get() { return this.getAttribute(attribute) || ""; }, set(value) { this.setAttribute(attribute, String(value)); } });
  };
  reflect(HTMLInputElement, "webkitdirectory", "webkitdirectory", "bool");
  reflect(HTMLInputElement, "incremental", "incremental", "bool");
  reflect(HTMLInputElement, "align", "align");
  reflect(HTMLTextAreaElement, "dirName", "dirname");
  for (const [property, attribute, kind] of [["allowPaymentRequest", "allowpaymentrequest", "bool"], ["credentialless", "credentialless", "bool"], ["csp", "csp"], ["browsingTopics", "browsingtopics", "bool"],
    ["adAuctionHeaders", "adauctionheaders", "bool"], ["privateToken", "privatetoken"]]) reflect(HTMLIFrameElement, property, attribute, kind);
  reflect(HTMLScriptElement, "attributionSrc", "attributionsrc");
  reflect(HTMLAnchorElement, "attributionSrc", "attributionsrc");
  reflect(HTMLImageElement, "attributionSrc", "attributionsrc");
  reflect(HTMLImageElement, "browsingTopics", "browsingtopics", "bool");
  for (const [property, attribute] of [["align", "align"], ["archive", "archive"], ["border", "border"], ["code", "code"], ["codeBase", "codebase"], ["codeType", "codetype"], ["hspace", "hspace"], ["standby", "standby"], ["vspace", "vspace"]]) reflect(HTMLObjectElement, property, attribute);
  reflect(HTMLObjectElement, "declare", "declare", "bool");
  addMember(HTMLObjectElement.prototype, "contentDocument", { get() { return null; } });
  addMember(HTMLObjectElement.prototype, "contentWindow", { get() { return null; } });
  define(HTMLObjectElement.prototype, "getSVGDocument", function getSVGDocument() { return null; });
  define(HTMLIFrameElement.prototype, "getSVGDocument", function getSVGDocument() { const d = this.contentDocument; return d && d.documentElement && d.documentElement.localName === "svg" ? d : null; });
  addMember(HTMLElement.prototype, "autocorrect", { get() { return this.getAttribute("autocorrect") !== "off"; }, set(value) { this.setAttribute("autocorrect", value ? "on" : "off"); } });
  reflect(HTMLElement, "virtualKeyboardPolicy", "virtualkeyboardpolicy");
  reflect(HTMLElement, "focusGroup", "focusgroup");
  reflect(HTMLElement, "focusGroupStart", "focusgroupstart");
  reflect(Element, "elementTiming", "elementtiming");
  addMember(HTMLElement.prototype, "editContext", { get() { return null; }, set(value) { if (value !== null && value !== undefined) throw new TypeError("Failed to set the 'editContext' property on 'HTMLElement': The provided value is not of type 'EditContext'."); } });
  addMember(HTMLInputElement.prototype, "list", { get() {
    const id = this.getAttribute("list");
    const root = this.getRootNode();
    const found = id && typeof root.getElementById === "function" ? root.getElementById(id) : null;
    return found && found.localName === "datalist" ? found : null;
  } });
  addMember(HTMLInputElement.prototype, "webkitEntries", { get() { return []; } });
  addMember(Element.prototype, "currentCSSZoom", { get() {
    if (!this.isConnected) return 1;
    let zoom = 1;
    for (let e = this; e; e = e.parentElement) zoom *= parseFloat(getComputedStyle(e).zoom) || 1;
    return zoom;
  } });
  define(HTMLScriptElement, "supports", function supports(type) { return ["classic", "module", "importmap", "speculationrules"].includes(String(type)); });
  for (const name of ["innerText", "textContent"]) {
    const original = Object.getOwnPropertyDescriptor(name === "innerText" ? HTMLElement.prototype : Node.prototype, name);
    if (original) addMember(HTMLScriptElement.prototype, name, { get() { return original.get.call(this); }, set(value) { original.set.call(this, value); } });
  }
  addMember(HTMLMediaElement.prototype, "sinkId", { get() { return ""; } });
  define(HTMLMediaElement.prototype, "setSinkId", function setSinkId(id) {
    id = String(id);
    return id === "" || id === "default" ? Promise.resolve() : Promise.reject(new DOMException("No audio device with the id '" + id + "' was found.", "NotFoundError"));
  });
  addMember(HTMLMediaElement.prototype, "loading", { get() { return this.getAttribute("loading") === "lazy" ? "lazy" : "eager"; }, set(value) { this.setAttribute("loading", String(value)); } });
  addMember(Screen.prototype, "isExtended", { get() { return false; } });
  if (typeof Window === "function") for (const [name, value] of [["TEMPORARY", 0], ["PERSISTENT", 1]]) addMember(Window, name, { value, enumerable: true, configurable: false });

  // ---- token lists over an attribute (rel of links, controlsList of media) ----
  const tokenLists = new WeakMap();
  class AttributeTokenList {
    #element; #attribute; #supported;
    constructor(element, attribute, supported) { this.#element = element; this.#attribute = attribute; this.#supported = supported; }
    #tokens() { return [...new Set((this.#element.getAttribute(this.#attribute) || "").split(/[\t\n\f\r ]+/).filter(Boolean))]; }
    #write(tokens) { this.#element.setAttribute(this.#attribute, tokens.join(" ")); }
    get length() { return this.#tokens().length; }
    get value() { return this.#element.getAttribute(this.#attribute) || ""; }
    set value(v) { this.#element.setAttribute(this.#attribute, String(v)); }
    item(index) { return this.#tokens()[index >>> 0] ?? null; }
    contains(token) { return this.#tokens().includes(String(token)); }
    #check(token) {
      token = String(token);
      if (token === "") throw new DOMException("The token provided must not be empty.", "SyntaxError");
      if (/[\t\n\f\r ]/.test(token)) throw new DOMException("The token provided ('" + token + "') contains HTML space characters, which are not valid in tokens.", "InvalidCharacterError");
      return token;
    }
    add(...tokens) { const now = this.#tokens(); for (const t of tokens.map((x) => this.#check(x))) if (!now.includes(t)) now.push(t); this.#write(now); }
    remove(...tokens) { const gone = tokens.map((x) => this.#check(x)); this.#write(this.#tokens().filter((t) => !gone.includes(t))); }
    toggle(token, force) {
      token = this.#check(token);
      const has = this.contains(token);
      if (has && force !== true) { this.remove(token); return false; }
      if (!has && force !== false) { this.add(token); return true; }
      return has;
    }
    replace(token, replacement) {
      token = this.#check(token); replacement = this.#check(replacement);
      const now = this.#tokens(), at = now.indexOf(token);
      if (at < 0) return false;
      now[at] = replacement;
      this.#write([...new Set(now)]);
      return true;
    }
    supports(token) {
      if (!this.#supported) throw new TypeError("Failed to execute 'supports' on 'DOMTokenList': DOMTokenList has no supported tokens.");
      return this.#supported.includes(String(token).toLowerCase());
    }
    forEach(callback, thisArg) { this.#tokens().forEach((t, i) => callback.call(thisArg, t, i, this)); }
    keys() { return this.#tokens().keys(); }
    values() { return this.#tokens().values(); }
    entries() { return this.#tokens().entries(); }
    [Symbol.iterator]() { return this.#tokens().values(); }
    toString() { return this.value; }
  }
  // (It is a DOMTokenList to a page: the class of the browser cannot be made over an attribute that is not its own, so this one stands in its chain.)
  if (typeof DOMTokenList === "function") Object.setPrototypeOf(AttributeTokenList.prototype, DOMTokenList.prototype);
  Object.defineProperty(AttributeTokenList.prototype, Symbol.toStringTag, { value: "DOMTokenList", configurable: true });
  const tokenList = (element, attribute, supported) => {
    let byName = tokenLists.get(element);
    if (!byName) tokenLists.set(element, (byName = new Map()));
    if (!byName.has(attribute)) byName.set(attribute, new Proxy(new AttributeTokenList(element, attribute, supported), {
      get(target, key) {
        if (typeof key === "string" && /^\d+$/.test(key)) return target.item(Number(key)) ?? undefined;
        const value = Reflect.get(target, key, target);
        return typeof value === "function" ? value.bind(target) : value;
      },
    }));
    return byName.get(attribute);
  };
  const REL_LINKS = ["noreferrer", "noopener"];
  for (const C of [HTMLAnchorElement, typeof HTMLAreaElement === "function" ? HTMLAreaElement : null, typeof HTMLFormElement === "function" ? HTMLFormElement : null]) {
    if (!C) continue;
    addMember(C.prototype, "relList", { get() { return tokenList(this, "rel", C === HTMLFormElement ? ["noreferrer", "noopener"] : REL_LINKS); } });
  }
  if (typeof SVGAElement === "function") addMember(SVGAElement.prototype, "relList", { get() { return tokenList(this, "rel", REL_LINKS); } });
  addMember(HTMLMediaElement.prototype, "controlsList", { get() { return tokenList(this, "controlslist", ["nodownload", "nofullscreen", "noremoteplayback"]); } });

  // ---- the HTML Sanitizer (https://wicg.github.io/sanitizer-api/) and the methods that insert markup ----
  const DANGEROUS_ELEMENTS = new Set(["script", "iframe", "frame", "frameset", "object", "embed", "applet", "base", "noscript", "template", "portal", "fencedframe"]);
  const DANGEROUS_URL = /^\s*(javascript|vbscript|data:text\/html)/i;
  const URL_ATTRIBUTES = new Set(["href", "src", "xlink:href", "action", "formaction", "data", "poster", "background", "cite", "srcset"]);
  const configs = new WeakMap();
  const names = (list) => (list || []).map((item) => (typeof item === "string" ? item : item.name).toLowerCase());
  class Sanitizer {
    constructor(config = {}) {
      if (typeof config === "string") config = config === "default" ? {} : (() => { throw new TypeError("Failed to construct 'Sanitizer': The provided value is not a valid SanitizerPresets."); })();
      configs.set(this, {
        elements: config.elements ? new Set(names(config.elements)) : null, removeElements: new Set(names(config.removeElements)), replaceWithChildrenElements: new Set(names(config.replaceWithChildrenElements)),
        attributes: config.attributes ? new Set(names(config.attributes)) : null, removeAttributes: new Set(names(config.removeAttributes)), comments: !!config.comments, dataAttributes: config.dataAttributes !== false,
      });
    }
    get() {
      const c = configs.get(this);
      const out = { removeElements: [...c.removeElements].map((name) => ({ name, namespace: "http://www.w3.org/1999/xhtml" })), removeAttributes: [...c.removeAttributes].map((name) => ({ name, namespace: null })), comments: c.comments, dataAttributes: c.dataAttributes };
      if (c.elements) out.elements = [...c.elements].map((name) => ({ name, namespace: "http://www.w3.org/1999/xhtml" }));
      if (c.attributes) out.attributes = [...c.attributes].map((name) => ({ name, namespace: null }));
      return out;
    }
    allowElement(element) { const c = configs.get(this), n = names([element])[0]; c.removeElements.delete(n); if (c.elements) c.elements.add(n); }
    removeElement(element) { const c = configs.get(this), n = names([element])[0]; c.removeElements.add(n); if (c.elements) c.elements.delete(n); }
    replaceElementWithChildren(element) { configs.get(this).replaceWithChildrenElements.add(names([element])[0]); }
    allowAttribute(attribute) { const c = configs.get(this), n = names([attribute])[0]; c.removeAttributes.delete(n); if (c.attributes) c.attributes.add(n); }
    removeAttribute(attribute) { const c = configs.get(this), n = names([attribute])[0]; c.removeAttributes.add(n); if (c.attributes) c.attributes.delete(n); }
    setComments(allow) { configs.get(this).comments = !!allow; }
    setDataAttributes(allow) { configs.get(this).dataAttributes = !!allow; }
    removeUnsafe() { const c = configs.get(this); for (const n of DANGEROUS_ELEMENTS) c.removeElements.add(n); }
    sanitize(input) {
      const fragment = input instanceof DocumentFragment ? input.cloneNode(true) : input instanceof Document ? (() => { const f = document.createDocumentFragment(); for (const n of input.childNodes) f.append(document.importNode(n, true)); return f; })() : (() => { throw new TypeError("Failed to execute 'sanitize' on 'Sanitizer': The provided value is not of type '(Document or DocumentFragment)'."); })();
      sanitizeTree(fragment, configs.get(this));
      return fragment;
    }
  }
  interfaceOf("Sanitizer", Sanitizer);
  const defaultConfig = { elements: null, removeElements: new Set(), replaceWithChildrenElements: new Set(), attributes: null, removeAttributes: new Set(), comments: false, dataAttributes: true };
  const sanitizeTree = (root, config) => {
    const visit = (parent) => {
      for (const node of [...parent.childNodes]) {
        if (node.nodeType === Node.COMMENT_NODE) { if (!config.comments) node.remove(); continue; }
        if (node.nodeType !== Node.ELEMENT_NODE) continue;
        const name = node.localName.toLowerCase();
        if (DANGEROUS_ELEMENTS.has(name) || config.removeElements.has(name) || (config.elements && !config.elements.has(name) && !config.replaceWithChildrenElements.has(name))) {
          if (config.replaceWithChildrenElements.has(name) && !DANGEROUS_ELEMENTS.has(name)) { visit(node); node.replaceWith(...node.childNodes); } else node.remove();
          continue;
        }
        if (config.replaceWithChildrenElements.has(name)) { visit(node); node.replaceWith(...node.childNodes); continue; }
        for (const attribute of [...node.attributes]) {
          const attributeName = attribute.name.toLowerCase();
          const allowed = config.attributes ? config.attributes.has(attributeName) || (config.dataAttributes && attributeName.startsWith("data-")) : true;
          if (attributeName.startsWith("on") || !allowed || config.removeAttributes.has(attributeName) || (URL_ATTRIBUTES.has(attributeName) && DANGEROUS_URL.test(attribute.value)) || attributeName === "srcdoc" || (attributeName.startsWith("data-") && !config.dataAttributes)) node.removeAttribute(attribute.name);
        }
        visit(node);
      }
    };
    visit(root);
    return root;
  };
  const configOf = (options) => {
    const sanitizer = options && options.sanitizer;
    if (sanitizer === undefined || sanitizer === null) return defaultConfig;
    if (sanitizer instanceof Sanitizer) return configs.get(sanitizer);
    if (typeof sanitizer === "string" && sanitizer === "default") return defaultConfig;
    return configs.get(new Sanitizer(sanitizer));
  };
  const contextOf = (node) => (node instanceof ShadowRoot ? node.host : node instanceof Element ? node : node.parentElement || document.body || document.documentElement);
  const parse = (node, html, config) => {
    const range = document.createRange();
    range.selectNodeContents(contextOf(node));
    const fragment = range.createContextualFragment(String(html));
    return config ? sanitizeTree(fragment, config) : fragment;
  };
  const sinks = (proto, sanitized) => {
    const unsafe = !sanitized;
    const suffix = unsafe ? "Unsafe" : "";
    const make = (name, place) => define(proto, name + "HTML" + suffix, { [name + "HTML" + suffix](html, options) { place(this, parse(this, html, unsafe ? null : configOf(options))); } }[name + "HTML" + suffix]);
    if (proto === Element.prototype) {
      make("before", (e, f) => e.before(f)); make("after", (e, f) => e.after(f)); make("replaceWith", (e, f) => e.replaceWith(f));
    }
    make("append", (e, f) => e.append(f)); make("prepend", (e, f) => e.prepend(f));
  };
  const streams = (proto, unsafe) => {
    const suffix = unsafe ? "Unsafe" : "";
    const stream = (name, insert) => define(proto, "stream" + name + "HTML" + suffix, { ["stream" + name + "HTML" + suffix](options) {
      const target = this, config = unsafe ? null : configOf(options);
      let buffer = "", inserted = [];
      const marker = document.createComment("");
      if (name === "") target.replaceChildren(marker);
      else if (name === "Append") target.append(marker);
      else if (name === "Prepend") target.prepend(marker);
      else if (name === "After") target.after(marker);
      else if (name === "Before") target.before(marker);
      else { target.replaceWith(marker); }
      return new WritableStream({
        write(chunk) {
          buffer += chunk;
          for (const n of inserted) n.remove();
          const fragment = parse(target instanceof ShadowRoot || name === "" || name === "Append" || name === "Prepend" ? target : target, buffer, config);
          inserted = [...fragment.childNodes];
          marker.before(...inserted);
        },
        close() { marker.remove(); },
      });
    } }["stream" + name + "HTML" + suffix]);
    for (const name of proto === Element.prototype ? ["", "Append", "Prepend", "After", "Before", "ReplaceWith"] : ["", "Append", "Prepend"]) stream(name === "ReplaceWith" ? "ReplaceWith" : name);
  };
  for (const proto of [Element.prototype, ShadowRoot.prototype]) { sinks(proto, false); sinks(proto, true); streams(proto, false); streams(proto, true); }
  define(Element.prototype, "setHTML", function setHTML(html, options) { this.replaceChildren(parse(this, html, configOf(options))); });
  define(ShadowRoot.prototype, "setHTML", function setHTML(html, options) { this.replaceChildren(parse(this, html, configOf(options))); });
  define(Document, "parseHTML", function parseHTML(html, options) {
    const made = Document.parseHTMLUnsafe(html);
    sanitizeTree(made.documentElement, configOf(options));
    return made;
  });
  addMember(ShadowRoot.prototype, "fullscreenElement", { get() { const e = document.fullscreenElement; return e && e.getRootNode() === this ? e : null; } });
  addMember(ShadowRoot.prototype, "pointerLockElement", { get() { const e = document.pointerLockElement; return e && e.getRootNode() === this ? e : null; } });
  define(ShadowRoot.prototype, "getSelection", function getSelection() { return document.getSelection(); });

  // ---- Document ----
  const stateOf = (command) => {
    const selection = getSelection();
    const node = selection && selection.anchorNode ? (selection.anchorNode.nodeType === 1 ? selection.anchorNode : selection.anchorNode.parentElement) : null;
    if (!node) return null;
    const style = getComputedStyle(node);
    switch (command.toLowerCase()) {
      case "bold": return parseInt(style.fontWeight, 10) >= 600 || style.fontWeight === "bold";
      case "italic": return style.fontStyle === "italic" || style.fontStyle === "oblique";
      case "underline": return style.textDecorationLine.includes("underline");
      case "strikethrough": return style.textDecorationLine.includes("line-through");
      case "subscript": return !!node.closest("sub") || style.verticalAlign === "sub";
      case "superscript": return !!node.closest("sup") || style.verticalAlign === "super";
      case "insertorderedlist": return !!node.closest("ol");
      case "insertunorderedlist": return !!node.closest("ul");
      case "justifyleft": return style.textAlign === "left" || style.textAlign === "start";
      case "justifycenter": return style.textAlign === "center";
      case "justifyright": return style.textAlign === "right" || style.textAlign === "end";
      case "justifyfull": return style.textAlign === "justify";
      default: return false;
    }
  };
  define(Document.prototype, "queryCommandState", function queryCommandState(command) { return !!stateOf(String(command)); });
  define(Document.prototype, "queryCommandIndeterm", function queryCommandIndeterm(command) {
    const selection = getSelection();
    if (!selection || selection.isCollapsed || !selection.rangeCount) return false;
    const range = selection.getRangeAt(0), seen = new Set();
    const walker = document.createTreeWalker(range.commonAncestorContainer, NodeFilter.SHOW_TEXT);
    const check = String(command);
    for (let n; (n = walker.nextNode());) {
      if (!range.intersectsNode(n) || !n.data.trim()) continue;
      const style = getComputedStyle(n.parentElement);
      const on = check.toLowerCase() === "bold" ? parseInt(style.fontWeight, 10) >= 600 : check.toLowerCase() === "italic" ? style.fontStyle === "italic" : check.toLowerCase() === "underline" ? style.textDecorationLine.includes("underline") : false;
      seen.add(on);
    }
    return seen.size > 1;
  });
  define(Document.prototype, "queryCommandValue", function queryCommandValue(command) {
    const selection = getSelection();
    const node = selection && selection.anchorNode ? (selection.anchorNode.nodeType === 1 ? selection.anchorNode : selection.anchorNode.parentElement) : null;
    if (!node) return "";
    const style = getComputedStyle(node);
    switch (String(command).toLowerCase()) {
      case "fontname": return style.fontFamily.split(",")[0].replace(/^["']|["']$/g, "");
      case "fontsize": return String(Math.max(1, Math.min(7, Math.round(parseFloat(style.fontSize) / 6 - 1))));
      case "forecolor": return style.color;
      case "backcolor": case "hilitecolor": return style.backgroundColor;
      case "formatblock": { const block = node.closest("h1,h2,h3,h4,h5,h6,p,blockquote,pre,div"); return block ? block.localName : ""; }
      default: return "";
    }
  });
  define(Document.prototype, "hasUnpartitionedCookieAccess", function hasUnpartitionedCookieAccess() { return Promise.resolve(true); });
  define(Document.prototype, "browsingTopics", function browsingTopics() { return Promise.resolve([]); });
  define(Document.prototype, "hasPrivateToken", function hasPrivateToken() { return Promise.resolve(false); });
  define(Document.prototype, "hasRedemptionRecord", function hasRedemptionRecord() { return Promise.resolve(false); });
  class FragmentDirective { constructor() { illegal(); } }
  interfaceOf("FragmentDirective", FragmentDirective);
  const directive = Object.create(FragmentDirective.prototype);
  addMember(Document.prototype, "fragmentDirective", { get() { return directive; } });

  // caretPositionFromPoint and caretRangeFromPoint: the place in the text that is at a point, found by asking the boxes of the characters.
  class CaretPosition {
    #node; #offset;
    constructor(token, node, offset) { if (token !== illegal) illegal(); this.#node = node; this.#offset = offset; }
    get offsetNode() { return this.#node; }
    get offset() { return this.#offset; }
    getClientRect() {
      const range = document.createRange();
      range.setStart(this.#node, this.#offset);
      range.collapse(true);
      const rects = range.getClientRects();
      return rects.length ? rects[0] : null;
    }
  }
  interfaceOf("CaretPosition", CaretPosition);
  const caretAt = (x, y) => {
    const element = document.elementFromPoint(x, y);
    if (!element) return null;
    let best = null;
    const walker = document.createTreeWalker(element, NodeFilter.SHOW_TEXT);
    const range = document.createRange();
    for (let node; (node = walker.nextNode());) {
      const text = node.data;
      if (!text.trim() && !text.length) continue;
      for (let i = 0; i < text.length; i++) {
        range.setStart(node, i);
        range.setEnd(node, i + 1);
        for (const r of range.getClientRects()) {
          if (y < r.top - 1 || y > r.bottom + 1) continue;
          const dx = x < r.left ? r.left - x : x > r.right ? x - r.right : 0;
          const distance = dx + Math.abs(y - (r.top + r.bottom) / 2) * 0.01;
          if (!best || distance < best.distance) best = { distance, node, offset: x > (r.left + r.right) / 2 ? i + 1 : i };
        }
      }
    }
    return best ? { node: best.node, offset: best.offset } : { node: element, offset: 0 };
  };
  define(Document.prototype, "caretPositionFromPoint", function caretPositionFromPoint(x, y) {
    const at = caretAt(Number(x), Number(y));
    return at ? new CaretPosition(illegal, at.node, at.offset) : null;
  });
  define(Document.prototype, "caretRangeFromPoint", function caretRangeFromPoint(x, y) {
    const at = caretAt(Number(x), Number(y));
    if (!at) return null;
    const range = document.createRange();
    range.setStart(at.node, at.offset);
    range.collapse(true);
    return range;
  });

  // Permissions policy: what a document may use, as the `allow` attributes of the frames above it say.
  const FEATURES = ["accelerometer", "ambient-light-sensor", "attribution-reporting", "autoplay", "bluetooth", "browsing-topics", "camera", "ch-ua", "clipboard-read", "clipboard-write", "compute-pressure", "cross-origin-isolated",
    "display-capture", "document-domain", "encrypted-media", "execution-while-not-rendered", "execution-while-out-of-viewport", "fullscreen", "gamepad", "geolocation", "gyroscope", "hid", "identity-credentials-get", "idle-detection",
    "keyboard-map", "local-fonts", "magnetometer", "microphone", "midi", "otp-credentials", "payment", "picture-in-picture", "publickey-credentials-create", "publickey-credentials-get", "screen-wake-lock", "serial", "storage-access",
    "sync-xhr", "usb", "web-share", "window-management", "xr-spatial-tracking"];
  const SELF_ONLY = new Set(["camera", "microphone", "geolocation", "fullscreen", "payment", "usb", "serial", "hid", "bluetooth", "midi", "display-capture", "accelerometer", "gyroscope", "magnetometer", "xr-spatial-tracking", "screen-wake-lock", "idle-detection", "local-fonts", "clipboard-read", "window-management", "web-share", "publickey-credentials-get", "publickey-credentials-create", "storage-access", "identity-credentials-get", "otp-credentials", "keyboard-map", "gamepad", "autoplay", "encrypted-media", "picture-in-picture", "attribution-reporting", "browsing-topics", "ambient-light-sensor", "compute-pressure", "cross-origin-isolated", "document-domain"]);
  const allowed = (frame, feature, origin) => {
    const policy = (frame.getAttribute("allow") || "").split(";").map((p) => p.trim().split(/\s+/)).find((p) => p[0] === feature);
    if (!policy) return !SELF_ONLY.has(feature) || (origin ? origin === new URL(frame.ownerDocument.URL).origin : true) && frame.src && new URL(frame.src, frame.baseURI).origin === new URL(frame.ownerDocument.URL).origin;
    const list = policy.slice(1);
    if (!list.length) return !origin || new URL(frame.src || "about:blank", frame.baseURI).origin === origin;
    return list.includes("*") || (origin ? list.includes(origin) : true);
  };
  const policies = new WeakMap();
  class PermissionsPolicy {
    constructor(token, frame) { if (token !== illegal) illegal(); policies.set(this, frame); }
    allowsFeature(feature, origin) {
      feature = String(feature);
      if (!FEATURES.includes(feature)) return false;
      const frame = policies.get(this);
      return !frame || allowed(frame, feature, origin === undefined ? undefined : new URL(String(origin), document.baseURI).origin);
    }
    features() { return [...FEATURES]; }
    allowedFeatures() { return FEATURES.filter((f) => this.allowsFeature(f)); }
    getAllowlistForFeature(feature) { feature = String(feature); return this.allowsFeature(feature) ? [policies.get(this) ? new URL(policies.get(this).src || "about:blank", document.baseURI).origin : new URL(document.URL).origin] : []; }
  }
  class FeaturePolicy extends PermissionsPolicy {}
  interfaceOf("PermissionsPolicy", PermissionsPolicy);
  interfaceOf("FeaturePolicy", FeaturePolicy);
  const documentPolicy = new FeaturePolicy(illegal, null);
  addMember(Document.prototype, "featurePolicy", { get() { return documentPolicy; } });
  addMember(HTMLIFrameElement.prototype, "featurePolicy", { get() { return new FeaturePolicy(illegal, this); } });

  // ---- Request, Response and Blob as streams of text ----
  if (typeof TextDecoderStream === "function") {
    define(Blob.prototype, "textStream", function textStream() { return this.stream().pipeThrough(new TextDecoderStream()); });
    for (const C of [typeof Response === "function" ? Response : null, typeof Request === "function" ? Request : null]) {
      if (C) define(C.prototype, "textStream", function textStream() { return (this.body || new Blob([]).stream()).pipeThrough(new TextDecoderStream()); });
    }
  }

  // ---- Range.expand and Selection.modify ----
  const isWordCharacter = (c) => /[\p{L}\p{N}_]/u.test(c);
  const textPosition = (node, offset, step) => {
    if (node.nodeType !== Node.TEXT_NODE) return null;
    const text = node.data;
    while (offset + step >= 0 && offset + step <= text.length && isWordCharacter(text[step < 0 ? offset + step : offset] || " ")) offset += step;
    return offset;
  };
  define(Range.prototype, "expand", function expand(unit = "") {
    unit = String(unit);
    if (unit === "word") {
      if (this.startContainer.nodeType === Node.TEXT_NODE) this.setStart(this.startContainer, textPosition(this.startContainer, this.startOffset, -1));
      if (this.endContainer.nodeType === Node.TEXT_NODE) this.setEnd(this.endContainer, textPosition(this.endContainer, this.endOffset, 1));
    } else if (unit === "sentence" || unit === "block") {
      const block = (this.commonAncestorContainer.nodeType === 1 ? this.commonAncestorContainer : this.commonAncestorContainer.parentElement).closest("p,div,li,td,th,h1,h2,h3,h4,h5,h6,blockquote,pre,body");
      if (block) this.selectNodeContents(block);
    }
  });
  if (typeof Selection === "function") {
    define(Selection.prototype, "modify", function modify(alter, direction, granularity) {
      alter = String(alter).toLowerCase(); direction = String(direction).toLowerCase(); granularity = String(granularity).toLowerCase();
      const forward = direction === "forward" || direction === "right";
      if (!this.rangeCount || (alter !== "move" && alter !== "extend")) return;
      const from = alter === "extend" ? { node: this.focusNode, offset: this.focusOffset } : forward ? { node: this.getRangeAt(0).endContainer, offset: this.getRangeAt(0).endOffset } : { node: this.getRangeAt(0).startContainer, offset: this.getRangeAt(0).startOffset };
      let { node, offset } = from;
      if (node.nodeType === Node.TEXT_NODE) {
        if (granularity === "character") offset = Math.max(0, Math.min(node.data.length, offset + (forward ? 1 : -1)));
        else if (granularity === "word") {
          const text = node.data;
          if (forward) { while (offset < text.length && !isWordCharacter(text[offset])) offset++; while (offset < text.length && isWordCharacter(text[offset])) offset++; }
          else { while (offset > 0 && !isWordCharacter(text[offset - 1])) offset--; while (offset > 0 && isWordCharacter(text[offset - 1])) offset--; }
        } else if (granularity === "lineboundary" || granularity === "paragraphboundary") offset = forward ? node.data.length : 0;
        else if (granularity === "documentboundary") {
          const root = document.body || document.documentElement;
          const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
          let last = null;
          if (forward) { for (let n; (n = walker.nextNode());) last = n; } else last = walker.nextNode();
          if (last) { node = last; offset = forward ? last.data.length : 0; }
        }
      }
      if (alter === "extend") this.extend(node, offset); else this.collapse(node, offset);
    });
  }

  // ---- Navigator: the older names and a few small members ----
  if (typeof navigator === "object" && typeof Navigator === "function") {
    const proto = Navigator.prototype;
    define(proto, "getInstalledRelatedApps", function getInstalledRelatedApps() { return Promise.resolve([]); });
    define(proto, "webkitGetUserMedia", function webkitGetUserMedia(constraints, success, failure) {
      if (typeof success !== "function" || typeof failure !== "function") throw new TypeError("Failed to execute 'webkitGetUserMedia' on 'Navigator': The callback provided as parameter " + (typeof success !== "function" ? 2 : 3) + " is not a function.");
      this.mediaDevices.getUserMedia(constraints).then(success, failure);
    });
    class DeprecatedStorageQuota {
      #persistent;
      constructor(token, persistent) { if (token !== illegal) illegal(); this.#persistent = persistent; }
      queryUsageAndQuota(success, failure) {
        if (typeof success !== "function") throw new TypeError("Failed to execute 'queryUsageAndQuota' on 'DeprecatedStorageQuota': The callback provided as parameter 1 is not a function.");
        navigator.storage.estimate().then((e) => success(e.usage, e.quota), (error) => failure && failure(error));
      }
      requestQuota(size, success, failure) {
        navigator.storage.estimate().then((e) => { if (success) success(Math.min(Number(size), e.quota)); }, (error) => failure && failure(error));
      }
    }
    interfaceOf("DeprecatedStorageQuota", DeprecatedStorageQuota);
    const persistent = new DeprecatedStorageQuota(illegal, true), temporary = new DeprecatedStorageQuota(illegal, false);
    if (navigator.storage && typeof navigator.storage.estimate === "function") {
      addMember(proto, "webkitPersistentStorage", { get() { return persistent; } });
      addMember(proto, "webkitTemporaryStorage", { get() { return temporary; } });
    }
    class NavigatorLogin {
      constructor() { illegal(); }
      setStatus(status) {
        status = String(status);
        if (status !== "logged-in" && status !== "logged-out") return Promise.reject(new TypeError("Failed to execute 'setStatus' on 'NavigatorLogin': The provided value '" + status + "' is not a valid enum value of type LoginStatus."));
        loginStatus = status;
        return Promise.resolve();
      }
    }
    let loginStatus = "logged-out";
    interfaceOf("NavigatorLogin", NavigatorLogin);
    const login = Object.create(NavigatorLogin.prototype);
    addMember(proto, "login", { get() { return login; } });
  }
})();
