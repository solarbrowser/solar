// What an image element knows of its picture (https://html.spec.whatwg.org/multipage/embedded-content.html#the-img-element): naturalWidth and naturalHeight, complete, decode() and
// the load and error events, for images that script makes (new Image(), img.src = ...), and for the ones of the markup when script asks. The file is fetched by the program
// (src/web-api/ImageLoad.cpp) and decoded by the canvas's natives (Skia); a document's own images are loaded by layout as before. canvas.js draws from what is kept here.
(() => {
  "use strict";
  const markTrusted = globalThis.__solarMarkTrusted;  // (an event the program makes is the browser's own: isTrusted)
  const trusted = (event) => { if (markTrusted) markTrusted(event); return event; };
  // (The URL made here: a page may put its own in the place of the global -- soundcloud's iframes do, with one that throws 'Invalid URL' for the address of the document -- and what this script reads with it is not for the page to change.)
  const URL = globalThis.URL;
  // (What decodes is canvas.js's, which a window runs when it is first used: it is asked for when a picture is first decoded, not as the window is made.)
  let natives = null;
  const imageNatives = () => {
    if (!natives) {
      natives = globalThis.__solarImageNatives || {};
      delete globalThis.__solarImageNatives;
    }
    return natives;
  };
  const fetchN = globalThis.__solarImageFetch;
  delete globalThis.__solarImageFetch;
  const delayLoad = globalThis.__solarDelayLoad, resumeLoad = globalThis.__solarResumeLoad;
  delete globalThis.__solarDelayLoad;
  delete globalThis.__solarResumeLoad;
  // (canvas.js, which comes before this, has taken __solarImageDecode and __solarImageFree away: it leaves them where this can reach, as __solarImageNatives.)
  if (typeof HTMLImageElement !== "function") return;
  const proto = HTMLImageElement.prototype;
  const states = new WeakMap();
  const ids = typeof FinalizationRegistry === "function" ? new FinalizationRegistry((id) => { if (natives && typeof natives.free === "function") natives.free(id); }) : null;
  const define = (target, name, descriptor) => Object.defineProperty(target, name, { configurable: true, enumerable: true, ...descriptor });
  const stateOf = (el) => {
    let s = states.get(el);
    if (!s) { s = { url: "", generation: 0, id: -1, w: 0, h: 0, complete: true, broken: false, started: false, waiters: [] }; states.set(el, s); }
    return s;
  };

  const finish = (el, s, generation, result) => {
    if (generation !== s.generation) return;  // (the source changed)
    if (s.id >= 0 && ids) ids.unregister(s);
    s.complete = true;
    if (s.release) { const release = s.release; s.release = null; release(); }
    if (result) {
      s.id = result[0]; s.w = result[1]; s.h = result[2]; s.broken = false;
      if (ids) ids.register(s, result[0], s);
    } else {
      s.id = -1; s.w = s.h = 0; s.broken = true;
    }
    const waiters = s.waiters.splice(0);
    Promise.resolve().then(() => {
      if (generation !== s.generation) { for (const w of waiters) w.reject(new DOMException("The source image cannot be decoded.", "EncodingError")); return; }
      el.dispatchEvent(trusted(new Event(result ? "load" : "error")));
      for (const w of waiters) (result ? w.resolve() : w.reject(new DOMException("The source image cannot be decoded.", "EncodingError")));
    });
  };
  const decodeBytes = (el, s, generation, bytes) => {
    let result = null;
    try { const decodeN = bytes ? imageNatives().decode : null; result = typeof decodeN === "function" ? decodeN(bytes) : null; } catch (e) { result = null; }
    finish(el, s, generation, result || null);
  };


  // ---- Which picture: src, srcset, sizes and picture (https://html.spec.whatwg.org/multipage/images.html#updating-the-image-data) ----
  const isSpace = (c) => c === " " || c === "\t" || c === "\n" || c === "\f" || c === "\r";
  // Parsing a srcset attribute: candidates with a URL and a width or density.
  const parseSrcset = (input) => {
    const candidates = [];
    let pos = 0;
    const n = input.length;
    for (;;) {
      while (pos < n && (isSpace(input[pos]) || input[pos] === ",")) pos++;
      if (pos >= n) return candidates;
      let start = pos;
      while (pos < n && !isSpace(input[pos])) pos++;
      let url = input.slice(start, pos);
      const descriptors = [];
      if (url.endsWith(",")) { url = url.replace(/,+$/, ""); }
      else {
        // The descriptors: up to the comma that is outside parentheses.
        let current = "", state = "in-descriptor";
        let depth = 0;
        for (;;) {
          while (pos < n && isSpace(input[pos]) && state !== "after") pos++;
          if (pos >= n) { if (current) descriptors.push(current); break; }
          const c = input[pos];
          if (state === "in-descriptor") {
            if (isSpace(c)) { if (current) { descriptors.push(current); current = ""; } state = "after"; }
            else if (c === ",") { pos++; if (current) descriptors.push(current); break; }
            else if (c === "(") { current += c; state = "in-parens"; }
            else current += c;
          } else if (state === "in-parens") {
            if (c === ")") { current += c; state = "in-descriptor"; } else current += c;
          } else {
            if (!isSpace(c)) state = "in-descriptor"; else { pos++; continue; }
            continue;
          }
          pos++;
        }
        if (state === "after" && current) descriptors.push(current);
      }
      if (url === "") continue;
      // Descriptors: w, x, h (h is accepted and ignored, and not with w and x); an error drops the candidate.
      let width = null, density = null, error = false, height = null;
      for (const d of descriptors) {
        const last = d[d.length - 1], value = d.slice(0, -1);
        if (last === "w" && /^\d+$/.test(value)) { if (width !== null || density !== null) error = true; else { width = parseInt(value, 10); if (width === 0) error = true; } }
        else if (last === "x" && /^-?(\d+|\d*\.\d+)([eE][-+]?\d+)?$/.test(value)) { if (width !== null || density !== null || height !== null) error = true; else { density = Number(value); if (density < 0) error = true; } }
        else if (last === "h" && /^\d+$/.test(value)) { if (density !== null || height !== null) error = true; else height = parseInt(value, 10); }
        else error = true;
      }
      if (height !== null && width === null) error = true;
      if (error) continue;
      candidates.push({ url, w: width, d: density });
    }
  };
  // The length a sizes attribute gives: the first entry whose media condition holds, or 100vw.
  const lengthPx = (text) => {
    text = text.trim();
    if (!/^(calc|min|max|clamp)\(|^[-+]?(\d+|\d*\.\d+)([eE][-+]?\d+)?[a-zA-Z%]*$/.test(text)) return null;
    if (/^[-+]?(\d+|\d*\.\d+)([eE][-+]?\d+)?$/.test(text) && Number(text) !== 0) return null;
    if (/%$/.test(text)) return null;
    if (/^-/.test(text) && !/^-?0/.test(text) && !/^calc|^min|^max|^clamp/.test(text)) return null;
    if (typeof document === "undefined" || !document.documentElement) return null;
    // A length that depends on the viewport alone needs no element and no layout of the page: a plain px/vw/vh/vmin/vmax is worked out here, and a
    // calc() of them is measured once for a size of the window (every image of a page asks the same few lengths; each ask was a layout of the page).
    const vw = typeof innerWidth === "number" ? innerWidth : 800, vh = typeof innerHeight === "number" ? innerHeight : 600;
    const plain = /^([-+]?(?:\d+|\d*\.\d+)(?:[eE][-+]?\d+)?)(px|vw|vh|vmin|vmax)$/.exec(text);
    if (plain) {
      const n = Number(plain[1]), u = plain[2];
      return u === "px" ? n : n * (u === "vw" ? vw : u === "vh" ? vh : u === "vmin" ? Math.min(vw, vh) : Math.max(vw, vh)) / 100;
    }
    const viewportOnly = !/[a-zA-Z%]/.test(text.replace(/\b(calc|min|max|clamp)\(|\d(?:px|vw|vh|vmin|vmax)\b/g, ""));
    const key = text + "|" + vw + "x" + vh;
    if (viewportOnly && lengthCache.has(key)) return lengthCache.get(key);
    const probe = document.createElement("div");
    probe.style.cssText = "position:absolute;visibility:hidden;margin:0;padding:0;border:0;height:0;width:" + text;
    if (probe.style.width === "") return null;
    document.documentElement.appendChild(probe);
    const w = probe.getBoundingClientRect().width;
    probe.remove();
    if (viewportOnly) { if (lengthCache.size > 64) lengthCache.clear(); lengthCache.set(key, w); }
    return w;
  };
  const lengthCache = new Map();
  const splitTop = (text, separator) => {
    const parts = []; let depth = 0, start = 0;
    for (let i = 0; i < text.length; i++) { const c = text[i]; if (c === "(") depth++; else if (c === ")") depth--; else if (c === separator && depth === 0) { parts.push(text.slice(start, i)); start = i + 1; } }
    parts.push(text.slice(start));
    return parts;
  };
  // sizes="auto" (for a lazy image): the width the image is drawn at, when it is drawn.
  const autoWidth = (el) => ((el.getAttribute("loading") || "").toLowerCase() === "lazy" && el.isConnected && el.getClientRects().length ? el.getBoundingClientRect().width : null);
  const sourceSize = (sizes, el) => {
    const fallback = () => (typeof innerWidth === "number" ? innerWidth : 800);
    if (sizes === null || sizes === undefined) return fallback();
    sizes = sizes.replace(/\/\*[^]*?\*\//g, " ");
    if (el && /^\s*auto\s*(,|$)/i.test(sizes)) { const w = autoWidth(el); if (w !== null) return w; sizes = sizes.replace(/^\s*auto\s*,?/i, ""); }
    const entries = splitTop(sizes, ",").map((e) => e.trim()).filter((e) => e !== "");
    for (let i = 0; i < entries.length; i++) {
      const entry = entries[i];
      // The length is the last token (or function) of the entry; what is before is the media condition.
      const m = /^(.*?)\s*((?:calc|min|max|clamp)\([^]*\)|[^\s()]+)$/.exec(entry);
      if (!m) continue;
      const width = lengthPx(m[2]);
      if (width === null) continue;
      const condition = m[1].trim();
      if (condition === "") { return width; }
      if (typeof matchMedia === "function" && matchMedia(condition.startsWith("(") || /^(not|only)\b/i.test(condition) ? condition : "(" + condition + ")").matches) return width;
    }
    return fallback();
  };
  const SUPPORTED_TYPES = new Set(["image/png", "image/jpeg", "image/gif", "image/webp", "image/svg+xml", "image/bmp", "image/x-icon", "image/vnd.microsoft.icon", "image/apng", "image/pjpeg"]);
  const pick = (candidates, sizes, el) => {
    if (candidates.length === 0) return null;
    const size = sourceSize(sizes, el);
    const list = candidates.map((c) => ({ url: c.url, d: c.w !== null ? c.w / size : c.d === null ? 1 : c.d }));
    const unique = [];
    for (const c of list) if (!unique.some((u) => u.d === c.d)) unique.push(c);
    const dpr = typeof devicePixelRatio === "number" ? devicePixelRatio : 1;
    for (const c of unique) if (c.d >= dpr) return c;
    return unique[unique.length - 1];
  };
  const selectedUrl = (el) => {
    const base = el.baseURI;
    const resolve = (u) => { try { return new URL(u, base).href; } catch (e) { return ""; } };
    const choose = (srcsetText, sizesText, src) => {
      const candidates = parseSrcset(srcsetText || "");
      if (src) candidates.push({ url: src, w: null, d: null });
      const picked = pick(candidates, sizesText, el);
      return picked === null ? { url: "", d: 1 } : { url: resolve(picked.url), d: picked.d || 1 };
    };
    const parent = el.parentNode;
    if (parent && parent.localName === "picture") {
      for (const child of parent.children) {
        if (child === el) break;
        if (child.localName !== "source") continue;
        const srcset = child.getAttribute("srcset");
        if (srcset === null) continue;
        const type = child.getAttribute("type");
        if (type !== null && type.trim() !== "" && !SUPPORTED_TYPES.has(type.trim().toLowerCase().split(";")[0].trim())) continue;
        const media = child.getAttribute("media");
        if (media !== null && media.trim() !== "" && typeof matchMedia === "function" && !matchMedia(media).matches) continue;
        const candidates = parseSrcset(srcset);
        if (candidates.length === 0) continue;
        const picked = pick(candidates, child.getAttribute("sizes"), el);
        if (picked) return { url: resolve(picked.url), d: picked.d || 1 };
      }
    }
    const src = el.getAttribute("src");
    return choose(el.getAttribute("srcset"), el.getAttribute("sizes"), src ? src : "");
  };

  // The picture of the element is fetched (if the source is a new one).
  const load = (el) => {
    const s = stateOf(el);
    const selection = selectedUrl(el);
    const url = selection.url;
    if (s.started && url === s.url) { s.density = selection.d; return s; }
    s.started = true;
    s.url = url;
    s.density = selection.d;
    const generation = ++s.generation;
    if (s.id >= 0 && ids) { ids.unregister(s); if (natives && typeof natives.free === "function") natives.free(s.id); }
    s.id = -1; s.w = s.h = 0; s.broken = false;
    if (!url) { s.complete = true; return s; }
    s.complete = false;
    if (/^https?:/i.test(url) && typeof fetchN === "function") {
      const handle = fetchN(url, (status, type, bytes) => {
        if (status >= 200 && status < 300 && bytes) decodeBytes(el, s, generation, bytes); else finish(el, s, generation, null);
      });
      if (handle < 0) Promise.resolve().then(() => finish(el, s, generation, null));
    } else if (typeof fetch === "function") {
      // (A blob or a data address, or a program with no fetching of its own: fetch() has them.)
      fetch(url).then((r) => (r.ok ? r.arrayBuffer() : null)).then((bytes) => decodeBytes(el, s, generation, bytes), () => finish(el, s, generation, null));
    } else {
      Promise.resolve().then(() => finish(el, s, generation, null));
    }
    return s;
  };

  // The interface.
  const srcOriginal = Object.getOwnPropertyDescriptor(proto, "src");
  define(proto, "src", {
    get() { return srcOriginal && srcOriginal.get ? srcOriginal.get.call(this) : this.getAttribute("src") || ""; },
    set(v) { if (srcOriginal && srcOriginal.set) srcOriginal.set.call(this, v); else this.setAttribute("src", String(v)); load(this); },
  });
  const sized = (name) => ({
    get() {
      // (An image of the markup is asked for here the first time: the document's own load is the layout's.)
      const s = load(this);
      return s.complete && !s.broken ? s[name] / (s.density > 0 ? s.density : 1) : 0;
    },
  });
  // width and height: what the element is drawn at; when it is not drawn, what its attribute says, or the natural size.
  const dimension = (name, natural, sides) => ({
    get() {
      if (this.isConnected && this.getClientRects().length > 0) {
        const r = this.getBoundingClientRect(), style = getComputedStyle(this);
        const extra = sides.reduce((sum, side) => sum + (parseFloat(style["padding" + side]) || 0) + (parseFloat(style["border" + side + "Width"]) || 0), 0);
        return Math.max(0, Math.round(r[name] - extra));
      }
      const attribute = this.getAttribute(name);
      if (attribute !== null && /^\s*\d+/.test(attribute)) return parseInt(attribute, 10);
      return this[natural];
    },
    set(v) { v = Number(v); this.setAttribute(name, String(Number.isFinite(v) && v >= 0 ? Math.trunc(v) % 4294967296 : 0)); },
  });
  define(proto, "width", dimension("width", "naturalWidth", ["Left", "Right"]));
  define(proto, "height", dimension("height", "naturalHeight", ["Top", "Bottom"]));
  define(proto, "naturalWidth", sized("w"));
  define(proto, "naturalHeight", sized("h"));
  define(proto, "complete", { get() { return load(this).complete; } });
  define(proto, "currentSrc", { get() { return load(this).url; } });
  Object.defineProperty(proto, "decode", {
    value: function decode() {
      const s = load(this);
      if (s.complete) return s.broken ? Promise.reject(new DOMException("The source image cannot be decoded.", "EncodingError")) : Promise.resolve();
      return new Promise((resolve, reject) => s.waiters.push({ resolve, reject }));
    },
    writable: true, configurable: true, enumerable: true,
  });

  // new Image(width, height)
  if (typeof document !== "undefined") {
    const ImageConstructor = function Image(width, height) {
      if (!new.target) throw new TypeError("Failed to construct 'Image': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      const el = document.createElement("img");
      if (width !== undefined) el.setAttribute("width", String(width));
      if (height !== undefined) el.setAttribute("height", String(height));
      return el;
    };
    ImageConstructor.prototype = proto;
    Object.defineProperty(globalThis, "Image", { value: ImageConstructor, writable: true, configurable: true, enumerable: false });
  }

  // For canvas.js: the element's picture as the natives hold it, with whether it is there.
  Object.defineProperty(globalThis, "__solarImageBitmap", {
    value: (el) => { const s = load(el); return { complete: s.complete, broken: s.broken, id: s.id, w: s.w, h: s.h }; },
    writable: true, configurable: true, enumerable: false,
  });

  // The images of the markup are loaded as the page is made, and the window's load event waits for them.
  if (typeof MutationObserver === "function" && typeof document !== "undefined") {
    const start = (el) => {
      if (!(el.hasAttribute("src") || el.hasAttribute("srcset") || (el.parentNode && el.parentNode.localName === "picture"))) return;
      const s = stateOf(el);
      if (s.started) return;
      const holding = typeof delayLoad === "function" && document.readyState !== "complete" && delayLoad();
      load(el);
      if (holding) { if (s.complete) resumeLoad(); else s.release = resumeLoad; }
    };
    const scan = (root) => { if (root.nodeType === 1) for (const el of root.localName === "img" ? [root] : root.querySelectorAll("img")) start(el); };
    // A source given to an image that is there (setAttribute, as a video page gives its thumbnails theirs) is a picture to load as much as one it came with: the page waits for
    // its load event before showing it, and layout does not ask for a picture that is not shown.
    const watcher = new MutationObserver((records) => {
      for (const r of records) {
        if (r.type === "attributes") load(r.target);
        else for (const n of r.addedNodes) scan(n);
      }
    });
    watcher.observe(document, { childList: true, subtree: true, attributes: true, attributeFilter: ["src", "srcset", "sizes"] });
    __solarObserveTags(watcher, ["img"]);  // (a record only for what adds an img or changes one: not one for each node the parser inserts)
    document.addEventListener("DOMContentLoaded", () => scan(document.documentElement), { once: true });
  }
})();
