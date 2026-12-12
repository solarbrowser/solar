/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <string>

#include "solar/html/HtmlBindings.h"

// Form controls and forms (https://html.spec.whatwg.org/#forms): the value and checkedness of inputs, textareas, selects and options,
// the form that owns a control, labels, what a click on a control does (toggle, submit, reset), and the submission of a form. It is written
// in script, over the attributes of the elements, as the rest of the window's interfaces are.
namespace solar::html {

namespace {

#include "FormsValidity.inc"

const char* const kFormScript = R"JS(
(function () {
  // (The URL made here: a page may put its own in the place of the global -- soundcloud's iframes do, with one that throws 'Invalid URL' for the address of the document -- and what this script reads with it is not for the page to change.)
  const URL = globalThis.URL;
  const setHelper = globalThis.__solarSetHelper;
  const submitPost = globalThis.__solarSubmitPost;
  const navigationPolicy = globalThis.__solarNavigationPolicy;
  // The referrer policy of a link or form that is about to navigate: rel=noreferrer is no referrer, else its referrerpolicy; empty is the document's.
  const policyOf = (el, submitterEl) => {
    const rel = String((el && el.getAttribute && el.getAttribute("rel")) || "").toLowerCase().split(/\s+/);
    if (rel.includes("noreferrer")) return "no-referrer";
    const own = (submitterEl && submitterEl.getAttribute && submitterEl.getAttribute("referrerpolicy")) || (el && el.getAttribute && el.getAttribute("referrerpolicy")) || "";
    return String(own).toLowerCase();
  };
  const withPolicy = (el, submitterEl) => { if (typeof navigationPolicy === "function") navigationPolicy(policyOf(el, submitterEl)); };
  // The field select() was last called on, and what the user had done then: a "copy" button selects a field of its own (which does not give it the focus here) and copies.
  let lastSelected = null;
  const pickFiles = globalThis.__solarPickFiles;
  delete globalThis.__solarPickFiles;
  const openNative = globalThis.__solarOpenWindow;
  delete globalThis.__solarOpenWindow;
  const saveNative = globalThis.__solarSaveDownload;
  delete globalThis.__solarSaveDownload;
  const fetchNative = globalThis.fetch;
  // A link with a download attribute gives the user the file instead of going to it, where the file is the page's to read (https://html.spec.whatwg.org/multipage/links.html#downloading-resources).
  const download = (link) => {
    if (typeof saveNative !== "function" || typeof fetchNative !== "function" || !link.hasAttribute("href") || !link.hasAttribute("download")) return false;
    let url;
    try { url = new URL(link.getAttribute("href"), link.baseURI); } catch (e) { return false; }
    if (url.protocol !== "blob:" && url.protocol !== "data:" && url.origin !== location.origin) return false;
    let name = link.getAttribute("download");
    if (!name && /^https?:$/.test(url.protocol)) { const last = url.pathname.split("/").pop(); try { name = decodeURIComponent(last); } catch (e) { name = last; } }
    fetchNative(url.href).then((response) => (response.ok ? response.arrayBuffer() : null)).then((bytes) => { if (bytes) saveNative(name || "download", new Uint8Array(bytes)); }, () => {});
    return true;
  };
  // One new tab for each thing the user does (a page may not open them by itself).
  let openedFor = -1;
  const openTab = (url, method, body, type) => {
    const did = document[Symbol.for("solar.activation")];
    if (typeof did !== "number" || performance.now() - did > 5000 || did === openedFor) return false;
    openedFor = did;
    openNative(String(url), method || "GET", body, type);
    return true;
  };
  const writeClipboard = globalThis.__solarClipboardWrite, readClipboard = globalThis.__solarClipboardRead;
  delete globalThis.__solarClipboardWrite;
  delete globalThis.__solarClipboardRead;
  const nativeChanged = globalThis.__solarFormChanged;
  const markTrusted = globalThis.__solarMarkTrusted;
  const trusted = (event) => { if (markTrusted) markTrusted(event); return event; };
  const formChanged = (e) => { if (e && nativeChanged) nativeChanged(e); };
  const define = (proto, name, get, set) => Object.defineProperty(proto, name, { get, set, enumerable: true, configurable: true });
  const method = (proto, name, fn) => Object.defineProperty(proto, name, { value: fn, writable: true, enumerable: true, configurable: true });
  const str = (proto, prop, attr = prop.toLowerCase(), fallback = "") => define(proto, prop, function () { const v = this.getAttribute(attr); return v === null ? fallback : v; }, function (v) { this.setAttribute(attr, String(v)); });
  const bool = (proto, prop, attr = prop.toLowerCase()) => define(proto, prop, function () { return this.hasAttribute(attr); }, function (v) { if (v) this.setAttribute(attr, ""); else this.removeAttribute(attr); });
  const int = (proto, prop, attr, fallback) => define(proto, prop, function () { const n = parseInt(this.getAttribute(attr), 10); return Number.isFinite(n) ? n : fallback; }, function (v) { this.setAttribute(attr, String(Math.trunc(Number(v)))); });
  const enumerated = (proto, prop, attr, values, fallback) => define(proto, prop, function () { const v = (this.getAttribute(attr) || "").toLowerCase(); return values.includes(v) ? v : fallback; }, function (v) { this.setAttribute(attr, String(v)); });

  const I = HTMLInputElement.prototype, T = HTMLTextAreaElement.prototype, B = HTMLButtonElement.prototype, S = HTMLSelectElement.prototype;
  const O = HTMLOptionElement.prototype, L = HTMLLabelElement.prototype, F = HTMLFormElement.prototype;
  const inputTypes = ["hidden", "text", "search", "tel", "url", "email", "password", "date", "month", "week", "time", "datetime-local", "number", "range", "color", "checkbox", "radio", "file", "submit", "image", "reset", "button"];
  const textTypes = ["text", "search", "tel", "url", "email", "password", "number", "date", "month", "week", "time", "datetime-local"];
  const state = new WeakMap();  // element → { value, dirty, checked, checkedDirty, indeterminate, start, end }
  const stateOf = (e) => { let s = state.get(e); if (!s) { s = { value: "", dirty: false, checked: false, checkedDirty: false, indeterminate: false, start: 0, end: 0, direction: "none" }; state.set(e, s); } return s; };
  const typeOf = (e) => { const t = (e.getAttribute("type") || "").toLowerCase(); return inputTypes.includes(t) ? t : "text"; };

  // ---- Shared: name, disabled, form, labels, validity ----
  // Reference target: a shadow root can name one element in it that stands for its host when something points at the host.
  const referenceTargets = new WeakMap();
  Object.defineProperty(ShadowRoot.prototype, "referenceTarget", { get() { return referenceTargets.has(this) ? referenceTargets.get(this) : null; }, set(v) { referenceTargets.set(this, v === null ? null : String(v)); }, enumerable: true, configurable: true });
  const attachShadow = Element.prototype.attachShadow;
  Object.defineProperty(Element.prototype, "attachShadow", { value: function attachShadow_(init) { const root = attachShadow.call(this, init); if (init && init.referenceTarget !== undefined && init.referenceTarget !== null) referenceTargets.set(root, String(init.referenceTarget)); return root; }, writable: true, enumerable: true, configurable: true });
  const standsFor = (host, test) => {
    for (let h = host, depth = 0; h && h.shadowRoot && depth < 16; ++depth) {
      const name = h.shadowRoot.referenceTarget;
      if (name === null) return false;
      const inner = h.shadowRoot.getElementById(name);
      if (!inner) return false;
      if (test(inner)) return true;
      h = inner;
    }
    return false;
  };
  const sameRoot = (a, b) => a.getRootNode() === b.getRootNode();
  const formOf = (e) => {
    const id = e.getAttribute("form");
    if (id !== null) {
      const f = e.getRootNode().getElementById ? e.getRootNode().getElementById(id) : null;
      if (f instanceof HTMLFormElement) return f;
      if (f && standsFor(f, (x) => x instanceof HTMLFormElement)) return f;
      return null;
    }
    for (let p = e.parentNode; p; p = p.parentNode) if (p instanceof HTMLFormElement) return p;
    return null;
  };
  const disabledNow = (e) => {
    if (e.hasAttribute("disabled")) return true;
    for (let p = e.parentNode; p; p = p.parentNode) if (p instanceof HTMLFieldSetElement && p.hasAttribute("disabled")) { const legend = Array.prototype.find.call(p.children, (c) => c instanceof HTMLLegendElement); if (!legend || !legend.contains(e)) return true; }
    return false;
  };
  const labelsOf = (e) => {
    const root = e.getRootNode();
    const all = root.querySelectorAll ? Array.from(root.querySelectorAll("label")) : [];
    return all.filter((l) => l.control === e);
  };
  for (const proto of [I, T, B, S, HTMLFieldSetElement.prototype, HTMLOutputElement.prototype, HTMLObjectElement.prototype]) {
    if (!proto) continue;
    define(proto, "form", function () { return formOf(this); });
  }
  for (const proto of [I, T, B, S]) {
    str(proto, "name"); bool(proto, "disabled"); str(proto, "autocomplete");
    define(proto, "labels", function () { return labelsOf(this); });
    define(proto, "willValidate", function () { return !disabledNow(this) && !this.hasAttribute("readonly"); });
    define(proto, "validity", function () { return { valid: true, valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: false }; });
    define(proto, "validationMessage", function () { return ""; });
    method(proto, "checkValidity", function () { return true; });
    method(proto, "reportValidity", function () { return true; });
    method(proto, "setCustomValidity", function () {});
  }
  for (const proto of [I, T]) {
    bool(proto, "readOnly", "readonly"); bool(proto, "required"); str(proto, "placeholder");
    int(proto, "maxLength", "maxlength", -1); int(proto, "minLength", "minlength", -1);
  }

  // ---- input ----
  define(I, "type", function () { return typeOf(this); }, function (v) { this.setAttribute("type", String(v)); });
  for (const [prop, attr] of [["accept", "accept"], ["alt", "alt"], ["dirName", "dirname"], ["max", "max"], ["min", "min"], ["pattern", "pattern"], ["step", "step"], ["formAction", "formaction"], ["formEnctype", "formenctype"], ["formMethod", "formmethod"], ["formTarget", "formtarget"], ["useMap", "usemap"]]) str(I, prop, attr);
  bool(I, "multiple"); bool(I, "formNoValidate", "formnovalidate"); bool(I, "defaultChecked", "checked");
  int(I, "size", "size", 20); int(I, "width", "width", 0); int(I, "height", "height", 0);
  define(I, "src", function () { const v = this.getAttribute("src"); return v === null ? "" : new URL(v, this.baseURI).href; }, function (v) { this.setAttribute("src", String(v)); });
  define(I, "defaultValue", function () { return this.getAttribute("value") || ""; }, function (v) { this.setAttribute("value", String(v)); });
  // (The files of a file input are what the user picked: a FileList, the same one until they pick again.)
  class FileList {
    constructor() { throw new TypeError("Illegal constructor"); }
    get length() { let n = 0; while (Object.prototype.hasOwnProperty.call(this, n)) n++; return n; }
    item(index) { const i = index >>> 0; return Object.prototype.hasOwnProperty.call(this, i) ? this[i] : null; }
    [Symbol.iterator]() { return Array.prototype[Symbol.iterator].call(this); }
  }
  Object.defineProperty(FileList.prototype, Symbol.toStringTag, { value: "FileList", configurable: true });
  Object.defineProperty(globalThis, "FileList", { value: FileList, writable: true, configurable: true });
  const listOf = (files) => {
    const list = Object.create(FileList.prototype);
    files.forEach((file, i) => Object.defineProperty(list, i, { value: file, enumerable: true }));
    return list;
  };
  define(I, "files", function () {
    if (typeOf(this) !== "file") return null;
    const s = stateOf(this);
    return s.files || (s.files = listOf([]));
  }, function (value) { if (typeOf(this) === "file" && value instanceof FileList) { stateOf(this).files = value; formChanged(this); } });
  let picking = false;
  // The user is shown their files for the input, if what is going on is something they did (once for each thing they did).
  let pickedFor = -1;
  const openPicker = (input) => {
    if (typeof pickFiles !== "function" || picking || disabledNow(input)) return;
    const did = document[Symbol.for("solar.activation")];
    if (typeof did !== "number" || performance.now() - did > 5000 || did === pickedFor) return;
    pickedFor = did;
    picking = true;
    pickFiles(input.accept || "", input.multiple, (files) => {
      picking = false;
      if (files === null) { input.dispatchEvent(new Event("cancel", { bubbles: true })); return; }
      stateOf(input).files = listOf(files);
      formChanged(input);
      input.dispatchEvent(trusted(new Event("input", { bubbles: true, composed: true })));
      input.dispatchEvent(trusted(new Event("change", { bubbles: true })));
    });
  };
  method(I, "showPicker", function showPicker() { if (typeOf(this) === "file") openPicker(this); });
  const sanitize = (e, v) => sanitizeFull(e, v);
  define(I, "value", function () {
    const t = typeOf(this), s = stateOf(this);
    if (t === "checkbox" || t === "radio") { const v = this.getAttribute("value"); return v === null ? "on" : v; }
    if (t === "file") return s.files && s.files.length ? "C:\\fakepath\\" + s.files[0].name : "";
    if (s.dirty) return s.value;
    return sanitize(this, this.getAttribute("value") || (t === "range" ? "" : ""));
  }, function (v) {
    const t = typeOf(this);
    if (v === null) v = "";
    if (t === "checkbox" || t === "radio" || t === "hidden" || t === "submit" || t === "reset" || t === "button" || t === "image") { this.setAttribute("value", String(v)); return; }
    if (t === "file") { if (v === "") { stateOf(this).files = null; formChanged(this); } else throw new DOMException("Failed to set the 'value' property on 'HTMLInputElement': This input element accepts a filename, which may only be programmatically set to the empty string.", "InvalidStateError"); return; }
    const s = stateOf(this);
    const old = this.value;
    s.value = sanitize(this, String(v)); s.dirty = true;
    if (s.value !== old) { s.start = s.end = s.value.length; s.direction = "none"; }
    formChanged(this);
  });
  define(I, "checked", function () { const s = stateOf(this); return s.checkedDirty ? s.checked : this.hasAttribute("checked"); }, function (v) { setChecked(this, !!v); });
  define(I, "indeterminate", function () { return stateOf(this).indeterminate; }, function (v) { stateOf(this).indeterminate = !!v; formChanged(this); });
  define(I, "valueAsNumber", function () { const n = parseFloat(this.value); return Number.isFinite(n) ? n : NaN; }, function (v) { this.value = String(v); });
  define(I, "valueAsDate", function () { return null; });
  method(I, "stepUp", function (n = 1) { const step = parseFloat(this.step) || 1; this.value = String((parseFloat(this.value) || 0) + step * n); });
  method(I, "stepDown", function (n = 1) { this.stepUp(-n); });
  // The radio buttons of a group: same name, same form (or none) and the same tree.
  const groupOf = (e) => {
    const name = e.getAttribute("name");
    if (!name) return [e];
    const form = e.form, root = e.getRootNode();
    return Array.from(root.querySelectorAll ? root.querySelectorAll("input") : []).filter((o) => typeOf(o) === "radio" && o.getAttribute("name") === name && o.form === form);
  };
  const setChecked = (e, v) => {
    const s = stateOf(e);
    s.checked = v; s.checkedDirty = true;
    if (v && typeOf(e) === "radio") for (const o of groupOf(e)) if (o !== e) { const os = stateOf(o); os.checked = false; os.checkedDirty = true; formChanged(o); }
    formChanged(e);
  };
  // Selection in text controls.
  const selectionApplies = (e) => e instanceof HTMLTextAreaElement || ["text", "search", "tel", "url", "password"].includes(typeOf(e));
  const clampSel = (e) => { const s = stateOf(e), n = e.value.length; s.start = Math.min(s.start, n); s.end = Math.min(Math.max(s.end, s.start), n); return s; };
  for (const proto of [I, T]) {
    define(proto, "selectionStart", function () { if (!selectionApplies(this)) return null; return clampSel(this).start; }, function (v) { const s = clampSel(this); s.start = Math.min(Math.max(0, v | 0), this.value.length); if (s.end < s.start) s.end = s.start; formChanged(this); });
    define(proto, "selectionEnd", function () { if (!selectionApplies(this)) return null; return clampSel(this).end; }, function (v) { const s = clampSel(this); s.end = Math.min(Math.max(s.start, v | 0), this.value.length); formChanged(this); });
    define(proto, "selectionDirection", function () { return selectionApplies(this) ? stateOf(this).direction : null; }, function (v) { stateOf(this).direction = String(v); });
    method(proto, "select", function () { const s = stateOf(this); s.start = 0; s.end = this.value.length; formChanged(this); });
    method(proto, "setSelectionRange", function (a, b, d = "none") { const n = this.value.length, s = stateOf(this); s.start = Math.min(a | 0, n); s.end = Math.min(Math.max(b | 0, s.start), n); s.direction = d; formChanged(this); });
    method(proto, "setRangeText", function (text, a, b) {
      const s = clampSel(this), v = this.value;
      if (a === undefined) { a = s.start; b = s.end; }
      this.value = v.slice(0, a) + text + v.slice(b);
      s.start = s.end = a + String(text).length;
    });
  }

  // ---- textarea ----
  const textOf = (e) => { let t = ""; for (const c of e.childNodes) if (c.nodeType === 3) t += c.data; return t.replace(/^\n/, ""); };
  define(T, "defaultValue", function () { return textOf(this); }, function (v) { this.textContent = String(v); });
  define(T, "value", function () { const s = stateOf(this); return (s.dirty ? s.value : textOf(this)).replace(/\r\n?/g, "\n"); }, function (v) { const s = stateOf(this), old = this.value; s.value = v === null ? "" : String(v); s.dirty = true; if (this.value !== old) { s.start = s.end = this.value.length; s.direction = "none"; } formChanged(this); });
  define(T, "type", function () { return "textarea"; });
  define(T, "textLength", function () { return this.value.length; });
  int(T, "rows", "rows", 2); int(T, "cols", "cols", 20); str(T, "wrap", "wrap", "soft");

  // ---- button ----
  define(B, "type", function () { const t = (this.getAttribute("type") || "").toLowerCase(); return t === "button" || t === "reset" ? t : "submit"; }, function (v) { this.setAttribute("type", String(v)); });
  str(B, "value"); for (const [prop, attr] of [["formAction", "formaction"], ["formEnctype", "formenctype"], ["formMethod", "formmethod"], ["formTarget", "formtarget"]]) str(B, prop, attr);
  bool(B, "formNoValidate", "formnovalidate");

  // ---- option and select ----
  const selectOf = (o) => { for (let p = o.parentNode; p; p = p.parentNode) { if (p instanceof HTMLSelectElement) return p; if (!(p instanceof HTMLOptGroupElement)) return null; } return null; };
  const optionsOf = (sel) => { const out = []; for (const c of sel.children) { if (c instanceof HTMLOptionElement) out.push(c); else if (c instanceof HTMLOptGroupElement) for (const o of c.children) if (o instanceof HTMLOptionElement) out.push(o); } return out; };
  const strip = (v) => v.replace(/[\t\n\f\r ]+/g, " ").trim();
  define(O, "text", function () { return strip(this.textContent); }, function (v) { this.textContent = String(v); });
  define(O, "value", function () { const v = this.getAttribute("value"); return v === null ? this.text : v; }, function (v) { this.setAttribute("value", String(v)); });
  define(O, "label", function () { const v = this.getAttribute("label"); return v === null ? this.text : v; }, function (v) { this.setAttribute("label", String(v)); });
  bool(O, "disabled"); bool(O, "defaultSelected", "selected");
  define(O, "form", function () { const s = selectOf(this); return s ? s.form : null; });
  define(O, "index", function () { const s = selectOf(this); return s ? optionsOf(s).indexOf(this) : 0; });
  define(O, "selected", function () { const s = stateOf(this); if (s.checkedDirty) return s.checked; const sel = selectOf(this); if (sel) resetSelection(sel); const t = stateOf(this); return t.checkedDirty ? t.checked : this.hasAttribute("selected"); },
    function (v) { const s = stateOf(this); s.checked = !!v; s.checkedDirty = true; const sel = selectOf(this); if (sel && v && !sel.multiple) for (const o of optionsOf(sel)) if (o !== this) { const os = stateOf(o); os.checked = false; os.checkedDirty = true; } formChanged(sel); });
  // A select with no selected option (and not multiple, with display size 1) selects its first non-disabled option.
  const resetSelection = (sel) => {
    const options = optionsOf(sel);
    if (sel.multiple || options.some((o) => stateOf(o).checkedDirty && stateOf(o).checked)) return;
    const withAttr = options.filter((o) => o.hasAttribute("selected") && !stateOf(o).checkedDirty);
    if (withAttr.length) { const keep = sel.multiple ? withAttr : [withAttr[withAttr.length - 1]]; for (const o of options) { const s = stateOf(o); s.checked = keep.includes(o); s.checkedDirty = true; } return; }
    if (parseInt(sel.getAttribute("size"), 10) > 1) return;
    const first = options.find((o) => !o.hasAttribute("disabled"));
    for (const o of options) { const s = stateOf(o); s.checked = o === first; s.checkedDirty = true; }
  };
  define(S, "options", function () { return optionsOf(this); });
  define(S, "selectedOptions", function () { resetSelection(this); return optionsOf(this).filter((o) => o.selected); });
  define(S, "length", function () { return optionsOf(this).length; });
  define(S, "type", function () { return this.multiple ? "select-multiple" : "select-one"; });
  define(S, "selectedIndex", function () { resetSelection(this); return optionsOf(this).findIndex((o) => o.selected); }, function (v) { const options = optionsOf(this); options.forEach((o, i) => { const s = stateOf(o); s.checked = i === v; s.checkedDirty = true; }); formChanged(this); });
  define(S, "value", function () { resetSelection(this); const o = optionsOf(this).find((x) => x.selected); return o ? o.value : ""; }, function (v) { let found = false; for (const o of optionsOf(this)) { const s = stateOf(o); s.checked = !found && o.value === String(v); s.checkedDirty = true; if (s.checked) found = true; } formChanged(this); });
  bool(S, "multiple"); bool(S, "required"); int(S, "size", "size", 0);
  method(S, "item", function (i) { return optionsOf(this)[i] || null; });
  method(S, "namedItem", function (n) { return optionsOf(this).find((o) => o.id === n || o.getAttribute("name") === n) || null; });
  method(S, "add", function (el, before) { const ref = typeof before === "number" ? optionsOf(this)[before] || null : before; (ref && ref.parentNode ? ref.parentNode : this).insertBefore(el, ref || null); });
  method(S, "remove", function (i) { if (arguments.length === 0) return Element.prototype.remove.call(this); const o = optionsOf(this)[i]; if (o) o.remove(); });

  // ---- label ----
  define(L, "htmlFor", function () { return this.getAttribute("for") || ""; }, function (v) { this.setAttribute("for", String(v)); });
  const labelable = (e) => e instanceof HTMLButtonElement || e instanceof HTMLMeterElement || e instanceof HTMLOutputElement || e instanceof HTMLProgressElement || e instanceof HTMLSelectElement || e instanceof HTMLTextAreaElement || (e instanceof HTMLInputElement && typeOf(e) !== "hidden");
  define(L, "control", function () {
    const id = this.getAttribute("for");
    if (id !== null) { const e = this.getRootNode().getElementById ? this.getRootNode().getElementById(id) : null; return e && (labelable(e) || standsFor(e, labelable)) ? e : null; }
    const all = this.querySelectorAll("*");
    for (const e of all) if (labelable(e)) return e;
    return null;
  });
  define(L, "form", function () { const c = this.control; return c ? c.form : null; });

  // ---- form ----
  const controlsOf = (form, withImages) => {
    const root = form.getRootNode();
    const all = root.querySelectorAll ? Array.from(root.querySelectorAll("input, button, select, textarea, fieldset, output, object")) : [];
    return all.filter((e) => formOf(e) === form && (withImages || !(e instanceof HTMLInputElement && typeOf(e) === "image")));
  };
  for (const [prop, attr] of [["acceptCharset", "accept-charset"], ["name", "name"], ["target", "target"], ["rel", "rel"]]) str(F, prop, attr);
  define(F, "action", function () { const v = this.getAttribute("action"); return v === null || v === "" ? this.ownerDocument.URL : new URL(v, this.baseURI).href; }, function (v) { this.setAttribute("action", String(v)); });
  enumerated(F, "method", "method", ["get", "post", "dialog"], "get");
  enumerated(F, "enctype", "enctype", ["application/x-www-form-urlencoded", "multipart/form-data", "text/plain"], "application/x-www-form-urlencoded");
  define(F, "encoding", function () { return this.enctype; }, function (v) { this.enctype = v; });
  bool(F, "noValidate", "novalidate");
  enumerated(F, "autocomplete", "autocomplete", ["on", "off"], "on");
  // form.elements: an HTMLFormControlsCollection, in which a name several controls have is a RadioNodeList of them.
  const illegalConstructor = () => { throw new TypeError("Illegal constructor"); };
  class RadioNodeList extends NodeList {
    constructor() { illegalConstructor(); }
    get value() { for (const e of this) if (e instanceof HTMLInputElement && typeOf(e) === "radio" && e.checked) return e.value; return ""; }
    set value(v) {
      v = String(v);
      for (const e of this) if (e instanceof HTMLInputElement && typeOf(e) === "radio" && (e.value === v || (v === "on" && !e.hasAttribute("value")))) { e.checked = true; return; }
    }
  }
  const controlList = (C, nodes) => {
    const list = Object.create(C.prototype);
    nodes.forEach((node, i) => Object.defineProperty(list, i, { value: node, enumerable: true, configurable: true }));
    Object.defineProperty(list, "length", { value: nodes.length, configurable: true });
    return list;
  };
  const named = (nodes, name) => nodes.filter((e) => e.id === name || e.getAttribute("name") === name);
  class HTMLFormControlsCollection extends HTMLCollection {
    constructor() { illegalConstructor(); }
    item(i) { return this[i >>> 0] || null; }
    namedItem(name) {
      name = String(name);
      if (!name) return null;
      const matches = named(Array.from(this), name);
      return matches.length > 1 ? controlList(RadioNodeList, matches) : matches[0] || null;
    }
  }
  for (const [name, C] of [["RadioNodeList", RadioNodeList], ["HTMLFormControlsCollection", HTMLFormControlsCollection]]) {
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    Object.defineProperty(C.prototype, Symbol.iterator, { value: Array.prototype[Symbol.iterator], writable: true, configurable: true });
    Object.defineProperty(globalThis, name, { value: C, writable: true, enumerable: false, configurable: true });
  }
  define(F, "elements", function () {
    const controls = controlsOf(this);
    const list = controlList(HTMLFormControlsCollection, controls);
    for (const control of controls) {
      for (const name of [control.id, control.getAttribute("name")]) {
        if (name && !(name in list)) Object.defineProperty(list, name, { get: () => list.namedItem(name), configurable: true });
      }
    }
    return list;
  });
  define(F, "length", function () { return controlsOf(this).length; });
  method(F, "checkValidity", function () { return true; });
  method(F, "reportValidity", function () { return true; });
  const entriesOf = (form, submitter, withFiles) => {
    const entries = [];
    for (const e of controlsOf(form, true)) {
      const name = e.getAttribute("name");
      if (disabledNow(e) || e instanceof HTMLFieldSetElement || e instanceof HTMLOutputElement || e instanceof HTMLObjectElement) continue;
      if (e === submitter && e instanceof HTMLInputElement && typeOf(e) === "image") { entries.push([name ? name + ".x" : "x", "0"], [name ? name + ".y" : "y", "0"]); continue; }
      if (e instanceof HTMLButtonElement || (e instanceof HTMLInputElement && /^(submit|image|reset|button)$/.test(typeOf(e)))) { if (e === submitter && name && !(e instanceof HTMLInputElement && typeOf(e) === "button") && typeOf(e) !== "reset") entries.push([name, e.value]); continue; }
      if (!name) continue;
      if (e instanceof HTMLInputElement) {
        const t = typeOf(e);
        if ((t === "checkbox" || t === "radio")) { if (e.checked) entries.push([name, e.value]); continue; }
        if (t === "file") {
          if (!withFiles) continue;
          const files = e.files;
          if (files && files.length) for (const f of files) entries.push([name, f]);
          else entries.push([name, new File([], "", { type: "application/octet-stream" })]);
          continue;
        }
        entries.push([name, e.value]);
      } else if (e instanceof HTMLSelectElement) { for (const o of optionsOf(e)) if (o.selected && !o.hasAttribute("disabled")) entries.push([name, o.value]); }
      else if (e instanceof HTMLTextAreaElement) entries.push([name, e.value.replace(/\r?\n/g, "\r\n")]);
    }
    return entries;
  };
  // The formdata event: the form's entries as a FormData its listeners may change, and what is sent is what they leave.
  globalThis.FormDataEvent = class FormDataEvent extends Event {
    #formData;
    constructor(type, init) {
      if (!init || !(init.formData instanceof FormData)) throw new TypeError("Failed to construct 'FormDataEvent': required member formData is undefined or not a FormData.");
      super(type, init);
      this.#formData = init.formData;
    }
    get formData() { return this.#formData; }
  };
  const constructing = new WeakSet();
  const announce = (form, entries) => {
    if (constructing.has(form)) throw new DOMException("The form is already constructing its entry list.", "InvalidStateError");
    constructing.add(form);
    try {
      const data = new FormData();
      for (const [name, value] of entries) data.append(name, value);
      form.dispatchEvent(new FormDataEvent("formdata", { bubbles: true, formData: data }));
      return Array.from(data);
    } finally { constructing.delete(form); }
  };
  // FormData(form, submitter): the entry list of the form, for the constructor in the fetch module.
  if (typeof globalThis.__solarRegisterForm === "function") {
    const register = globalThis.__solarRegisterForm;
    delete globalThis.__solarRegisterForm;
    register(function (form, submitter) {
      if (!(form instanceof HTMLFormElement)) throw new TypeError("Failed to construct 'FormData': parameter 1 is not of type 'HTMLFormElement'.");
      if (submitter !== undefined && submitter !== null) {
        if (!(submitter instanceof HTMLElement) || !((submitter instanceof HTMLButtonElement && submitter.type === "submit") || (submitter instanceof HTMLInputElement && /^(submit|image)$/.test(typeOf(submitter))))) throw new TypeError("Failed to construct 'FormData': The specified element is not a submit button.");
        if (submitter.form !== form) throw new DOMException("The specified element is not owned by this form element.", "NotFoundError");
      }
      return announce(form, entriesOf(form, submitter || null, true));
    });
  }
  const encode = (s) => encodeURIComponent(s).replace(/%20/g, "+").replace(/[!'()~]/g, (c) => "%" + c.charCodeAt(0).toString(16).toUpperCase());
  const submit = (form, submitter) => {
    const method = submitter && submitter.hasAttribute("formmethod") ? submitter.formMethod : form.method;
    let action = submitter && submitter.hasAttribute("formaction") ? new URL(submitter.getAttribute("formaction"), form.baseURI).href : form.action;
    if (method === "dialog") return;
    const entries = announce(form, entriesOf(form, submitter, true));
    const textOf = (v) => (typeof v === "string" ? v : v.name);
    const query = entries.map(([n, v]) => encode(n) + "=" + encode(textOf(v))).join("&");
    const url = new URL(action);
    const targeted = submitter && submitter.hasAttribute("formtarget") ? submitter.getAttribute("formtarget") : form.getAttribute("target");
    const blank = typeof openNative === "function" && String(targeted || "").toLowerCase() === "_blank";
    if (method === "get" || !/^https?:$/.test(url.protocol)) { url.search = query; if (blank) openTab(url.href); else { withPolicy(form, submitter); location.assign(url.href); } return; }
    // POST: the address and the body go to the program, which navigates.
    const enc = submitter && submitter.hasAttribute("formenctype") ? submitter.formEnctype : form.enctype;
    if (enc === "multipart/form-data" && typeof submitPost === "function") {
      // (The body is a Blob: the files are bytes, which a string would not keep.)
      const boundary = "----SolarFormBoundary" + Math.random().toString(36).slice(2) + Math.random().toString(36).slice(2);
      const quoted = (s) => s.replace(/\r/g, "%0D").replace(/\n/g, "%0A").replace(/"/g, "%22");
      const parts = [];
      for (const [name, value] of entries) {
        parts.push("--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + quoted(name) + "\"");
        if (typeof value === "string") parts.push("\r\n\r\n" + value + "\r\n");
        else parts.push("; filename=\"" + quoted(value.name) + "\"\r\nContent-Type: " + (value.type || "application/octet-stream") + "\r\n\r\n", value, "\r\n");
      }
      parts.push("--" + boundary + "--\r\n");
      if (blank) openTab(url.href, "POST", new Blob(parts), "multipart/form-data; boundary=" + boundary);
      else submitPost(url.href, new Blob(parts), "multipart/form-data; boundary=" + boundary);
      return;
    }
    if (blank) {
      openTab(url.href, "POST", enc === "text/plain" ? entries.map(([n, v]) => n + "=" + textOf(v)).join("\r\n") : query, enc === "text/plain" ? "text/plain" : "application/x-www-form-urlencoded");
      return;
    }
    withPolicy(form, submitter);
    if (typeof submitPost === "function") submitPost(url.href, enc === "text/plain" ? entries.map(([n, v]) => n + "=" + textOf(v)).join("\r\n") : query, enc === "text/plain" ? "text/plain" : "application/x-www-form-urlencoded");
    else { url.search = query; location.assign(url.href); }
  };
  method(F, "submit", function () { submit(this, null); });
  method(F, "requestSubmit", function (submitter) {
    if (submitter !== undefined && submitter !== null) {
      if (!(submitter instanceof HTMLElement) || !((submitter instanceof HTMLButtonElement && submitter.type === "submit") || (submitter instanceof HTMLInputElement && /^(submit|image)$/.test(typeOf(submitter))))) throw new TypeError("The specified element is not a submit button.");
      if (submitter.form !== this) throw new DOMException("The specified element is not owned by this form element.", "NotFoundError");
    }
    const event = new SubmitEvent("submit", { bubbles: true, cancelable: true, submitter: submitter || null });
    if (this.dispatchEvent(event)) submit(this, submitter || null);
  });
  method(F, "reset", function () {
    if (!this.dispatchEvent(new Event("reset", { bubbles: true, cancelable: true }))) return;
    for (const e of controlsOf(this)) {
      if (e instanceof HTMLInputElement || e instanceof HTMLTextAreaElement) { const s = stateOf(e); s.dirty = false; s.checkedDirty = false; s.value = ""; s.files = null; }
      else if (e instanceof HTMLSelectElement) for (const o of optionsOf(e)) stateOf(o).checkedDirty = false;
      formChanged(e);
    }
  });
  if (typeof SubmitEvent === "undefined") {
    globalThis.SubmitEvent = class SubmitEvent extends Event { constructor(type, init = {}) { super(type, init); Object.defineProperty(this, "submitter", { value: init.submitter || null, enumerable: true }); } };
  }

  // ---- What a click does ----
  // The element a click reaches that has a behaviour of its own: the nearest link, button, input, label or summary.
  const activationTarget = (e) => {
    for (let p = e; p; p = p.parentNode) {
      if (!(p instanceof Element)) continue;
      if ((p instanceof HTMLAnchorElement || p instanceof HTMLAreaElement) && p.hasAttribute("href")) return p;
      if (p instanceof HTMLButtonElement || p instanceof HTMLInputElement || p instanceof HTMLLabelElement || p instanceof HTMLSelectElement || p instanceof HTMLTextAreaElement || p.localName === "summary") return p;
    }
    return null;
  };
  const preActivate = (t) => {
    if (!(t instanceof HTMLInputElement)) return null;
    const type = typeOf(t);
    if (type === "checkbox") { const s = stateOf(t); const before = { checked: t.checked, indeterminate: s.indeterminate }; setChecked(t, !before.checked); s.indeterminate = false; return before; }
    if (type === "radio") { const before = groupOf(t).map((r) => [r, r.checked]); setChecked(t, true); return before; }
    return null;
  };
  const postActivate = (t, ev, before) => {
    if (ev.defaultPrevented) {
      if (t instanceof HTMLInputElement) {
        const type = typeOf(t);
        if (type === "checkbox" && before) { const s = stateOf(t); s.checked = before.checked; s.indeterminate = before.indeterminate; }
        if (type === "radio" && before) for (const [r, c] of before) { const s = stateOf(r); s.checked = c; s.checkedDirty = true; }
      }
      return;
    }
    if (t instanceof HTMLInputElement) {
      const type = typeOf(t);
      if (type === "checkbox" || type === "radio") { t.dispatchEvent(trusted(new Event("input", { bubbles: true, composed: true }))); t.dispatchEvent(trusted(new Event("change", { bubbles: true }))); }
      else if (type === "submit" || type === "image") { const f = t.form; if (f && !disabledNow(t)) f.requestSubmit(t); }
      else if (type === "reset") { const f = t.form; if (f) f.reset(); }
      else if (type === "file") openPicker(t);
    } else if (t instanceof HTMLButtonElement) {
      const f = t.form;
      if (f && !disabledNow(t)) { if (t.type === "submit") f.requestSubmit(t); else if (t.type === "reset") f.reset(); }
    } else if (t instanceof HTMLLabelElement) {
      const c = t.control;
      if (c && !disabledNow(c) && c !== ev.target && !c.contains(ev.target)) c.click();
    } else if (t.localName === "summary" && t.parentNode instanceof HTMLDetailsElement && t.parentNode.firstElementChild === t) {
      t.parentNode.open = !t.parentNode.open;
    }
  };
  // The click of the program: the event, and then what the target does when no script stopped it. The pointer is where it was.
  const clickEvent = (x, y, button, detail = 1, more = null) => new (typeof PointerEvent === "function" ? PointerEvent : MouseEvent)("click", { bubbles: true, cancelable: true, composed: true, view: globalThis, clientX: x, clientY: y, button, detail, pointerId: -1, ...more });
  // What the user does is an activation (the Pointer Lock API asks for one): its time is kept for a while.
  const activate = () => { try { const key = Symbol.for("solar.activation"), prev = document[key]; let now = performance.now(); if (typeof prev === "number" && now <= prev) now = prev + 0.001; document[key] = now; } catch (e) {} };
  // A click event that a script dispatches on a check box or a radio button does what a click does (the legacy-pre-activation behaviour): the one the program or click() makes does it itself.
  let ownClick = null;
  const nativeDispatch = EventTarget.prototype.dispatchEvent;
  method(EventTarget.prototype, "dispatchEvent", function dispatchEvent(event) {
    if (arguments.length < 1 || event === ownClick || !(event instanceof MouseEvent) || event.type !== "click" || !(this instanceof HTMLInputElement) || !/^(checkbox|radio)$/.test(typeOf(this)) || disabledNow(this)) return nativeDispatch.apply(this, arguments);
    const before = preActivate(this);
    const proceed = nativeDispatch.apply(this, arguments);
    postActivate(this, event, before);
    return proceed;
  });
  setHelper("click", (target, x, y, button, screenX = 0, screenY = 0) => {
    activate();
    if (disabledNow(target) && target instanceof HTMLInputElement) return false;
    const t = activationTarget(target);
    const before = t ? preActivate(t) : null;
    // (A click of the keyboard or of the program has no pointer: at the origin, pointerId -1.)
    const ev = trusted(x || y ? clickEvent(x, y, button, 1, { pointerId: 1, pointerType: "mouse", screenX, screenY }) : clickEvent(x, y, button));
    const outer = ownClick;
    ownClick = ev;
    let proceed;
    try { proceed = target.dispatchEvent(ev); } finally { ownClick = outer; }
    if (t && !(t instanceof HTMLAnchorElement)) postActivate(t, ev, before);
    else if (t && proceed && download(t)) return false;  // (the program does not follow it)
    return proceed;
  });
  // element.click() does the same.
  method(HTMLElement.prototype, "click", function click() {
    if (this.hasAttribute("disabled") && /^(button|input|select|textarea|fieldset|optgroup|option)$/.test(this.localName)) return;
    const t = activationTarget(this);
    const before = t ? preActivate(t) : null;
    const ev = clickEvent(0, 0, 0, 0);
    const outer = ownClick;
    ownClick = ev;
    try { this.dispatchEvent(ev); } finally { ownClick = outer; }
    if (t && !(t instanceof HTMLAnchorElement)) postActivate(t, ev, before);
    else if (t && !ev.defaultPrevented && !download(t) && typeof openNative === "function") followFromScript(t);
  });
  // A link that script clicks goes where it says (a click of the user's is followed by the program).
  const followFromScript = (link) => {
    if (!link.isConnected && !link.hasAttribute("target")) return;
    if (!link.hasAttribute("href") || link.hasAttribute("download")) return;
    const url = new URL(link.getAttribute("href"), link.baseURI);
    if (!/^(https?|file):$/.test(url.protocol)) return;
    const base = document.querySelector("head > base[target]");
    const target = String(link.hasAttribute("target") ? link.getAttribute("target") : base ? base.getAttribute("target") : "").toLowerCase();
    if (target === "_blank") openTab(url.href);
    else if (link.isConnected) { withPolicy(link); location.assign(url.href); }
  };
  // With the pointer locked: the mouse events are the locked element's, and the position stays where it was.
  setHelper("locked", (type, x, y, button, buttons, mx, my) => {
    if (type !== "mousemove") activate();
    const t = document.pointerLockElement;
    if (!t) return true;
    const init = { bubbles: true, cancelable: true, composed: true, view: globalThis, clientX: x, clientY: y, button, buttons, movementX: mx, movementY: my };
    const proceed = t.dispatchEvent(new MouseEvent(type, { ...init, detail: type === "mousemove" ? 0 : 1 }));
    if (type === "mouseup") t.dispatchEvent(new MouseEvent("click", { ...init, detail: 1 }));
    return proceed;
  });
  // The pointer events of the mouse: they come before the mouse events of the same thing (Pointer Events), and when a script cancels the pointerdown the
  // mouse events of that press (down, move, up) are not sent.
  let onScreen = { screenX: 0, screenY: 0, movementX: 0, movementY: 0 };
  const placed = (moving) => (moving ? onScreen : { screenX: onScreen.screenX, screenY: onScreen.screenY });
  const pointerEvent = (type, x, y, button, buttons, related, bubbles = true) => new (typeof PointerEvent === "function" ? PointerEvent : MouseEvent)(type, {
    bubbles, cancelable: bubbles, composed: true, view: globalThis, clientX: x, clientY: y, button: type === "pointermove" || type.startsWith("pointerover") || type === "pointerout" || type === "pointerenter" || type === "pointerleave" ? -1 : button, buttons,
    relatedTarget: related || null, pointerId: 1, width: 1, height: 1, pressure: buttons ? 0.5 : 0, pointerType: "mouse", isPrimary: true, ...placed(type === "pointermove") });
  let mouseSuppressed = false;
  // Pointer capture (https://w3c.github.io/pointerevents/#pointer-capture): while the mouse's button is down, its events go to the element that asked for them. What was asked
  // takes effect before the next event, with lostpointercapture and gotpointercapture, and ends with the release of the button.
  let captured = null, wanted = null, pressed = 0;
  const notFound = () => new DOMException("No active pointer with the given id is found.", "NotFoundError");
  method(Element.prototype, "setPointerCapture", function setPointerCapture(id) {
    if (id !== 1) throw notFound();
    if (!this.isConnected) throw new DOMException("The element is not in a document.", "InvalidStateError");
    if (pressed) wanted = this;
  });
  method(Element.prototype, "releasePointerCapture", function releasePointerCapture(id) {
    if (id !== 1) throw notFound();
    if (wanted === this) wanted = null;
  });
  method(Element.prototype, "hasPointerCapture", function hasPointerCapture(id) { return id === 1 && wanted === this; });
  const applyCapture = (x, y, button, buttons) => {
    if (wanted && !wanted.isConnected) wanted = null;
    if (wanted === captured) return;
    const before = captured;
    captured = wanted;
    if (before) (before.isConnected ? before : document).dispatchEvent(trusted(pointerEvent("lostpointercapture", x, y, button, buttons, null, true)));
    if (captured) captured.dispatchEvent(trusted(pointerEvent("gotpointercapture", x, y, button, buttons)));
  };
  setHelper("pointer", (target, type, x, y, button, buttons, screenX = 0, screenY = 0, movementX = 0, movementY = 0) => {
    onScreen = { screenX, screenY, movementX, movementY };
    pressed = type === "mouseup" ? 0 : type === "mousedown" ? 1 : buttons;
    applyCapture(x, y, button, buttons);
    if (captured) target = captured;
    if (type !== "mousemove") activate();
    const pointerType = type === "mousedown" ? "pointerdown" : type === "mouseup" ? "pointerup" : "pointermove";
    const pointerOk = target.dispatchEvent(trusted(pointerEvent(pointerType, x, y, button, buttons)));
    if (pointerType === "pointerdown" && !pointerOk) mouseSuppressed = true;
    const skipMouse = mouseSuppressed;
    if (pointerType === "pointerup") mouseSuppressed = false;
    const releases = type === "mouseup";
    const proceed = skipMouse ? true : target.dispatchEvent(trusted(new MouseEvent(type, { bubbles: true, cancelable: true, composed: true, view: globalThis, clientX: x, clientY: y, button, buttons, detail: type === "mousemove" ? 0 : 1, ...placed(type === "mousemove") })));
    // A press gives the focus to the nearest thing that can take it, or takes it from what has it.
    if (type === "mousedown" && proceed && button === 0) {
      const before = document.activeElement;
      for (let p = target; p; p = p.parentNode instanceof Element ? p.parentNode : (p.parentNode && p.parentNode.host) || null) {
        if (typeof p.focus !== "function") continue;
        p.focus();
        if (document.activeElement === p || document.activeElement !== before) return proceed;
      }
      if (document.activeElement && document.activeElement !== document.body) document.activeElement.blur();
    }
    if (releases) { wanted = null; applyCapture(x, y, button, buttons); }
    return proceed;
  });
  // A key of the keyboard: the event goes to the target (the focused element, or the body).
  setHelper("key", (target, type, key, code, keyCode, repeat, mods) => {
    if (type === "keydown") activate();
    const ev = trusted(new KeyboardEvent(type, { bubbles: true, cancelable: true, composed: true, view: globalThis, key, code, keyCode, charCode: type === "keypress" ? keyCode : 0, repeat, ctrlKey: !!(mods & 1), shiftKey: !!(mods & 2), altKey: !!(mods & 4), metaKey: !!(mods & 8) }));
    try { if (ev.which === undefined || ev.which === 0) Object.defineProperty(ev, "which", { value: keyCode }); } catch (e) {}
    return target.dispatchEvent(ev);
  });
  // The pointer moved from one element to another: out and leave for the ones it left, over and enter for the ones it came into.
  setHelper("hover", (from, to, x, y, screenX = 0, screenY = 0, movementX = 0, movementY = 0) => {
    onScreen = { screenX, screenY, movementX, movementY };
    // (A captured pointer is over the capturing element, as far as the boundary events say.)
    if (captured) return;
    const chain = (e) => { const list = []; for (let p = e; p; p = p.parentNode instanceof Element ? p.parentNode : (p.parentNode && p.parentNode.host) || null) list.push(p); return list; };
    const before = chain(from), after = chain(to);
    const init = (related, bubbles) => ({ bubbles, cancelable: bubbles, composed: true, view: globalThis, clientX: x, clientY: y, relatedTarget: related, ...placed(false) });
    if (from) from.dispatchEvent(trusted(pointerEvent("pointerout", x, y, 0, 0, to)));
    for (const e of before) if (!after.includes(e)) e.dispatchEvent(trusted(pointerEvent("pointerleave", x, y, 0, 0, to, false)));
    if (to) to.dispatchEvent(trusted(pointerEvent("pointerover", x, y, 0, 0, from)));
    for (const e of after.slice().reverse()) if (!before.includes(e)) e.dispatchEvent(trusted(pointerEvent("pointerenter", x, y, 0, 0, from, false)));
    if (from) from.dispatchEvent(trusted(new MouseEvent("mouseout", init(to, true))));
    for (const e of before) if (!after.includes(e)) e.dispatchEvent(trusted(new MouseEvent("mouseleave", init(to, false))));
    if (to) to.dispatchEvent(trusted(new MouseEvent("mouseover", init(from, true))));
    for (const e of after.slice().reverse()) if (!before.includes(e)) e.dispatchEvent(trusted(new MouseEvent("mouseenter", init(from, false))));
  });
  // What the user typed is committed with a change event, at Enter or when the control loses the focus (https://html.spec.whatwg.org/multipage/input.html#common-event-behaviors).
  const commitChange = (e) => {
    const s = stateOf(e);
    if (s.committed === undefined) return;
    const was = s.committed;
    s.committed = undefined;
    if (e.value !== was) e.dispatchEvent(trusted(new Event("change", { bubbles: true })));
  };
  // (Listened to on the window before anything of the page's does, so that change comes before blur.)
  addEventListener("blur", (event) => {
    const target = event.composedPath()[0];
    if (target instanceof HTMLInputElement || target instanceof HTMLTextAreaElement) commitChange(target);
  }, true);
  // Typing: the control takes the text, as the user's input does.
  setHelper("input", (target, text, kind) => {
    if (!(target instanceof HTMLInputElement || target instanceof HTMLTextAreaElement)) return false;
    if (target.readOnly || disabledNow(target)) return false;
    if (target instanceof HTMLInputElement && !textTypes.includes(typeOf(target))) return false;
    if (kind === "enter") {
      if (target instanceof HTMLTextAreaElement) { text = "\n"; kind = "text"; }
      else {
        commitChange(target);
        const f = target.form;
        if (!f) return true;
        // Implicit submission: the form's default button is clicked; with none, the form is submitted if it has one text field.
        const button = Array.from(f.elements).find((e) => (e instanceof HTMLButtonElement && e.type === "submit") || (e instanceof HTMLInputElement && /^(submit|image)$/.test(typeOf(e))));
        if (button) { if (!disabledNow(button)) button.click(); }
        else if (Array.from(f.elements).filter((e) => e instanceof HTMLInputElement && textTypes.includes(typeOf(e))).length <= 1) f.requestSubmit();
        return true;
      }
    }
    const s = clampSel(target), v = target.value;
    let start = s.start, end = s.end, data = text;
    if (kind === "backspace") { if (start === end) start = Math.max(0, start - 1); data = ""; }
    else if (kind === "delete") { if (start === end) end = Math.min(v.length, end + 1); data = ""; }
    else if (kind === "left" || kind === "right" || kind === "home" || kind === "end") {
      const p = kind === "left" ? (start === end ? Math.max(0, start - 1) : start) : kind === "right" ? (start === end ? Math.min(v.length, end + 1) : end) : kind === "home" ? 0 : v.length;
      s.start = s.end = p; formChanged(target); return true;
    } else if (target instanceof HTMLInputElement && target.maxLength >= 0) data = data.slice(0, Math.max(0, target.maxLength - (v.length - (end - start))));
    if (data === "" && start === end) return true;
    const ok = target.dispatchEvent(new InputEvent("beforeinput", { bubbles: true, cancelable: true, composed: true, data: data || null, inputType: kind === "backspace" ? "deleteContentBackward" : kind === "delete" ? "deleteContentForward" : "insertText" }));
    if (!ok) return true;
    const next = v.slice(0, start) + data + v.slice(end);
    const edited = stateOf(target);
    if (edited.committed === undefined) edited.committed = v;
    const st = stateOf(target); st.value = target instanceof HTMLInputElement ? sanitizeTyping(target, next) : next; st.dirty = true; st.start = st.end = Math.min(start + data.length, st.value.length);
    target.dispatchEvent(trusted(new InputEvent("input", { bubbles: true, composed: true, data: data || null, inputType: kind === "backspace" ? "deleteContentBackward" : kind === "delete" ? "deleteContentForward" : "insertText" })));
    formChanged(target);
    return true;
  });
  const sanitizeTyping = (e, v) => (typeOf(e) === "number" || typeOf(e) === "range" || typeOf(e) === "color") ? v : sanitize(e, v);
  // An option chosen with the pointer or a key: mode 0 chooses it alone, 1 toggles it (a list that allows several), 2 extends from the one chosen last.
  setHelper("choose", (sel, index, mode) => {
    const options = optionsOf(sel), o = options[index];
    if (!o || o.hasAttribute("disabled") || disabledNow(sel)) return false;
    resetSelection(sel);
    const before = options.map((x) => x.selected);
    const put = (x, v) => { const s = stateOf(x); s.checked = v; s.checkedDirty = true; };
    const st = stateOf(sel);
    if (sel.multiple) {
      if (mode === 1) put(o, !o.selected);
      else if (mode === 2) { const a = st.anchor === undefined ? before.indexOf(true) : st.anchor; const from = a < 0 ? index : a; options.forEach((x, i) => put(x, i >= Math.min(from, index) && i <= Math.max(from, index) && !x.hasAttribute("disabled"))); }
      else options.forEach((x) => put(x, x === o));
      if (mode !== 2) st.anchor = index;
    } else options.forEach((x) => put(x, x === o));
    formChanged(sel);
    if (!options.some((x, i) => x.selected !== before[i])) return false;
    sel.dispatchEvent(trusted(new Event("input", { bubbles: true, composed: true })));
    sel.dispatchEvent(trusted(new Event("change", { bubbles: true })));
    return true;
  });
  setHelper("historyGo", (delta) => (typeof globalThis.__solarHistoryStep === "function" ? globalThis.__solarHistoryStep(delta) : false));
  // The selection of the page's text, as the pointer and the keys move it.
  setHelper("selectText", (an, ao, fn, fo) => { getSelection().setBaseAndExtent(an, ao, fn, fo); });
  setHelper("selectBlock", (el) => { getSelection().selectAllChildren(el); });
  setHelper("clearSelection", () => { getSelection().removeAllRanges(); });
  setHelper("selectedText", () => String(getSelection()));
  // window.open, window.opener and what the two windows may say to each other. The other window is another process's: what stands for it here has postMessage,
  // close, closed and location, and all of it goes through the browser, which knows who opened whom.
  const openWithOpener = globalThis.__solarWindowOpen, openerTab = globalThis.__solarWindowOpener, actOn = globalThis.__solarWindowAct, listenWindows = globalThis.__solarWindowListen;
  for (const name of ["__solarWindowOpen", "__solarWindowOpener", "__solarWindowAct", "__solarWindowListen"]) delete globalThis[name];
  if (typeof openWithOpener === "function") {
    const others = new Map(), gone = new Set();
    // (What a message may be: what JSON holds.)
    const post = (tab, message, targetOrigin, transfer) => {
      let target = "/";
      if (targetOrigin !== null && typeof targetOrigin === "object") target = targetOrigin.targetOrigin === undefined ? "/" : String(targetOrigin.targetOrigin);
      else if (targetOrigin !== undefined) target = String(targetOrigin);
      if (target !== "*" && target !== "/") {
        try { target = new URL(target).origin; } catch (e) { throw new DOMException("Failed to execute 'postMessage' on 'Window': Invalid target origin '" + target + "'.", "SyntaxError"); }
      }
      let data;
      try { data = JSON.stringify([message]); } catch (e) { throw new DOMException("Failed to execute 'postMessage' on 'Window': The object could not be cloned.", "DataCloneError"); }
      actOn(tab, 0, data, target);
    };
    const otherWindow = (tab) => {
      let other = others.get(tab);
      if (other) return other;
      let at = "about:blank";
      const go = (to) => { const next = new URL(String(to), document.baseURI); if (/^https?:$/.test(next.protocol)) { at = next.href; actOn(tab, 2, next.href); } };
      const location = { assign: go, replace: go, reload() {}, get href() { return at; }, set href(v) { go(v); } };
      other = {
        get closed() { return gone.has(tab); },
        close() { actOn(tab, 1); gone.add(tab); },
        focus() {}, blur() {},
        postMessage(message, targetOrigin, transfer) { post(tab, message, targetOrigin, transfer); },
        get location() { return location; }, set location(v) { go(v); },
        opener: null,
      };
      others.set(tab, other);
      return other;
    };
    listenWindows((kind, tab, origin, data, wanted) => {
      if (kind === 1) { gone.add(tab); return; }
      if (wanted !== "*" && wanted !== location.origin) return;
      let message;
      try { message = JSON.parse(data)[0]; } catch (e) { return; }
      const event = new MessageEvent("message", { data: message, origin });
      Object.defineProperty(event, "source", { value: otherWindow(tab), enumerable: true, configurable: true });
      globalThis.dispatchEvent(trusted(event));
    }, globalThis === globalThis.top);

    // Asked of the browser when it is first looked at.
    let opener;
    Object.defineProperty(globalThis, "opener", { enumerable: true, configurable: true,
      get() {
        if (opener === undefined) { const tab = globalThis === globalThis.top ? openerTab() : 0; opener = tab ? otherWindow(tab) : null; }
        return opener;
      },
      set(value) { opener = value; },
    });
    // window.close(): the browser closes only a tab that a page opened.
    Object.defineProperty(globalThis, "close", { writable: true, enumerable: true, configurable: true, value: function close() { actOn(0, 1); } });
    Object.defineProperty(globalThis, "open", { writable: true, enumerable: true, configurable: true, value: function open(address = "", target = "_blank", features = "") {
      const url = String(address) === "" || String(address) === "about:blank" ? null : new URL(String(address), document.baseURI);
      const name = String(target).toLowerCase();
      if (url && (name === "_self" || name === "_top" || name === "_parent")) { location.assign(url.href); return globalThis; }
      if (url && !/^(https?|file):$/.test(url.protocol)) return null;
      if (/(^|[ ,])(noopener|noreferrer)([ ,=]|$)/i.test(String(features))) { if (url) openTab(url.href); return null; }
      const did = document[Symbol.for("solar.activation")];
      if (typeof did !== "number" || performance.now() - did > 5000 || did === openedFor) return null;
      openedFor = did;
      const tab = openWithOpener(url ? url.href : "", location.origin);
      return tab ? otherWindow(tab) : null;
    } });
  }
  // ---- Drag and drop (https://html.spec.whatwg.org/multipage/dnd.html): what a drag carries, and the events of one, made as the program says the pointer moves. ----
  const dragData = new WeakMap();
  const typeName = (type) => { const t = String(type).toLowerCase(); return t === "text" ? "text/plain" : t === "url" ? "text/uri-list" : t; };
  const stateOfData = (dt) => { const s = dragData.get(dt); if (!s) throw new TypeError("Illegal invocation"); return s; };
  // (A drag in progress lets only its start write and only its drop read: "protected" in between, where only the types are known.)
  class DataTransfer {
    constructor() {
      dragData.set(this, { strings: new Map(), files: [], mode: "readwrite" });
      this.dropEffect = "none";
      this.effectAllowed = "uninitialized";
    }
    get types() { const s = stateOfData(this); return s.files.length ? [...s.strings.keys(), "Files"] : [...s.strings.keys()]; }
    getData(type) {
      const s = stateOfData(this);
      if (s.mode === "protected") return "";
      const value = s.strings.get(typeName(type)) || "";
      return String(type).toLowerCase() === "url" ? value.split(/\r?\n/).find((line) => line && line[0] !== "#") || "" : value;
    }
    setData(type, value) { const s = stateOfData(this); if (s.mode === "readwrite") s.strings.set(typeName(type), String(value)); }
    clearData(type) { const s = stateOfData(this); if (s.mode !== "readwrite") return; if (type === undefined) s.strings.clear(); else s.strings.delete(typeName(type)); }
    get files() { const s = stateOfData(this); return listOf(s.mode === "protected" ? [] : s.files); }
    get items() {
      const s = stateOfData(this);
      const itemOf = (members) => Object.assign(Object.create(DataTransferItem.prototype), members);
      const items = [...s.strings.keys()].map((type) => itemOf({ kind: "string", type, getAsString(callback) { const v = s.strings.get(type); if (s.mode !== "protected" && callback) setTimeout(() => callback(v), 0); }, getAsFile: () => null }));
      for (const file of s.files) items.push(itemOf({ kind: "file", type: s.mode === "protected" ? "" : file.type, getAsString() {}, getAsFile: () => (s.mode === "protected" ? null : file) }));
      Object.defineProperties(items, {
        add: { value: (data, type) => { if (s.mode !== "readwrite") return null; if (data instanceof File) s.files.push(data); else s.strings.set(typeName(type), String(data)); return null; } },
        clear: { value: () => { if (s.mode === "readwrite") { s.strings.clear(); s.files.length = 0; } } },
      });
      return items;
    }
    setDragImage() {}
  }
  Object.defineProperty(DataTransfer.prototype, Symbol.toStringTag, { value: "DataTransfer", configurable: true });
  Object.defineProperty(globalThis, "DataTransfer", { value: DataTransfer, writable: true, configurable: true });
  class DataTransferItem { constructor() { throw new TypeError("Illegal constructor"); } }
  Object.defineProperty(DataTransferItem.prototype, Symbol.toStringTag, { value: "DataTransferItem", configurable: true });
  Object.defineProperty(globalThis, "DataTransferItem", { value: DataTransferItem, writable: true, configurable: true });
  let drag = null;  // { source (null for files from outside), data, target, allowed }
  const dragEvent = (target, type, x, y, mode, cancelable) => {
    dragData.get(drag.data).mode = mode;
    const event = trusted(new DragEvent(type, { bubbles: true, cancelable, composed: true, view: globalThis, clientX: x, clientY: y, button: 0, buttons: type === "drop" || type === "dragend" ? 0 : 1, dataTransfer: drag.data }));
    const proceed = target.dispatchEvent(event);
    dragData.get(drag.data).mode = "protected";
    return proceed;
  };
  const dragOver = (target, x, y) => {
    if (!drag) return false;
    if (target !== drag.target) {
      const before = drag.target;
      drag.target = target;
      if (target) dragEvent(target, "dragenter", x, y, "protected", true);
      if (before) dragEvent(before, "dragleave", x, y, "protected", false);
    }
    drag.data.dropEffect = "move" === drag.data.effectAllowed || /move/i.test(drag.data.effectAllowed) && !/copy|all|uninitialized/i.test(drag.data.effectAllowed) ? "move" : "copy";
    drag.allowed = !!target && !dragEvent(target, "dragover", x, y, "protected", true) && drag.data.dropEffect !== "none";
    return drag.allowed;
  };
  // What of the pressed thing is dragged: the nearest that says draggable, or a link or a picture that does not say otherwise.
  const draggableOf = (e) => {
    for (let p = e; p instanceof Element; p = p.parentElement) {
      const says = (p.getAttribute("draggable") || "").toLowerCase();
      if (says === "true") return p;
      if (says !== "false" && ((p instanceof HTMLAnchorElement && p.hasAttribute("href")) || p instanceof HTMLImageElement)) return p;
      if (p instanceof HTMLInputElement || p instanceof HTMLTextAreaElement) return null;
    }
    return null;
  };
  // The program's, one call a document: "start" in the one the drag begins in (what it carries comes back, "" where none begins), "tick" there as the pointer
  // moves, "over" and "leave" in the one under the pointer (`extra` is what is carried, for a document the drag did not begin in), "drop" there (the effect comes
  // back), "end" in the first with that effect; "fileover" and "filedrop" (`extra` the files) for files dragged in from outside.
  const carried = (extra) => {
    const made = new DataTransfer();
    try {
      const what = JSON.parse(extra);
      for (const [type, value] of what.s) dragData.get(made).strings.set(type, value);
      made.effectAllowed = what.e;
    } catch (e) {}
    return made;
  };
  setHelper("drag", (phase, target, x, y, extra) => {
    if (phase === "start") {
      const source = draggableOf(target);
      if (!source) return "";
      drag = { source, data: new DataTransfer(), target: null, allowed: false };
      const link = source instanceof HTMLAnchorElement ? source.href : source instanceof HTMLImageElement ? source.src : "";
      if (link) { drag.data.setData("text/uri-list", link); drag.data.setData("text/plain", link); }
      if (!dragEvent(source, "dragstart", x, y, "readwrite", true)) { drag = null; return ""; }
      source.dispatchEvent(trusted(pointerEvent("pointercancel", x, y, 0, 0)));
      return JSON.stringify({ s: [...dragData.get(drag.data).strings], e: drag.data.effectAllowed });
    }
    if (phase === "tick") { if (drag && drag.source) dragEvent(drag.source, "drag", x, y, "protected", true); return ""; }
    if (phase === "over") {
      if (!drag) drag = { source: null, data: carried(extra), target: null, allowed: false };
      return dragOver(target, x, y) ? "yes" : "";
    }
    if (phase === "leave") {
      if (!drag) return "";
      if (drag.target) dragEvent(drag.target, "dragleave", x, y, "protected", false);
      drag.target = null;
      drag.allowed = false;
      if (!drag.source) drag = null;
      return "";
    }
    if (phase === "drop") {
      if (!drag) return "none";
      let effect = "none";
      if (drag.target && drag.allowed) { dragEvent(drag.target, "drop", x, y, "readonly", true); effect = drag.data.dropEffect; }
      else if (drag.target) dragEvent(drag.target, "dragleave", x, y, "protected", false);
      drag.target = null;
      if (!drag.source) drag = null;
      return effect;
    }
    if (phase === "end") {
      if (drag && drag.source) {
        drag.data.dropEffect = extra || "none";
        dragEvent(drag.source, "dragend", x, y, "protected", false);
      }
      drag = null;
      return "";
    }
    if (phase === "fileover" || phase === "filedrop") {
      if (!drag) {
        drag = { source: null, data: new DataTransfer(), target: null, allowed: false };
        // (What is coming is not known until it is dropped: that it is files is.)
        dragData.get(drag.data).files.push(new File([], ""));
      }
      if (phase === "filedrop") { const held = dragData.get(drag.data).files; held.length = 0; held.push(...extra); }
      const allowed = dragOver(target, x, y);
      if (phase !== "filedrop") return allowed ? "yes" : "";
      if (drag.target && drag.allowed) { dragEvent(drag.target, "drop", x, y, "readonly", true); drag = null; return "copy"; }
      if (drag.target) dragEvent(drag.target, "dragleave", x, y, "protected", false);
      drag = null;
      // (A file input that a page did not stop takes what is dropped on it.)
      const input = target instanceof HTMLLabelElement ? target.control : target;
      if (input instanceof HTMLInputElement && typeOf(input) === "file" && !disabledNow(input) && extra.length) {
        stateOf(input).files = listOf(input.multiple ? extra : [extra[0]]);
        formChanged(input);
        input.dispatchEvent(trusted(new Event("input", { bubbles: true, composed: true })));
        input.dispatchEvent(trusted(new Event("change", { bubbles: true })));
        return "copy";
      }
    }
    return "";
  });
  // ---- The clipboard (https://w3c.github.io/clipboard-apis/): copy, cut and paste events, document.execCommand and navigator.clipboard. ----
  const clipboardEvent = (target, type, text) => {
    const data = new DataTransfer();
    if (text) data.setData("text/plain", text);
    const event = trusted(new ClipboardEvent(type, { bubbles: true, cancelable: true, composed: true, clipboardData: data }));
    return { proceed: (target || document.body || document).dispatchEvent(event), data };
  };
  // For the keys: null where no script stopped it, and otherwise what the script put on the clipboard.
  setHelper("clipboard", (target, type, text) => {
    const { proceed, data } = clipboardEvent(target, type, text);
    return proceed ? null : data.getData("text/plain");
  });
  const textField = (e) => (e instanceof HTMLTextAreaElement || (e instanceof HTMLInputElement && /^(text|search|url|tel|password|email|number)$/.test(typeOf(e)))) ? e : null;
  const selectionNow = () => {
    const just = lastSelected && lastSelected.did === document[Symbol.for("solar.activation")] && lastSelected.field.isConnected ? lastSelected.field : null;
    const field = textField(just) || textField(document.activeElement);
    if (field && field.selectionStart !== field.selectionEnd) return { field, target: field, text: typeOf(field) === "password" ? "" : field.value.slice(field.selectionStart, field.selectionEnd) };
    const selection = getSelection(), anchor = selection && selection.anchorNode;
    const target = field || (anchor && (anchor instanceof Element ? anchor : anchor.parentElement)) || document.activeElement;
    return { field: null, target, text: String(selection || "") };
  };
  // What the user did a moment ago lets script put things on the clipboard (not otherwise).
  const justDid = () => { const did = document[Symbol.for("solar.activation")]; return typeof did === "number" && performance.now() - did < 5000; };
  if (typeof writeClipboard === "function") {
    const command = (name) => String(name).toLowerCase();
    method(Document.prototype, "execCommand", function execCommand(name) {
      const what = command(name);
      if (what !== "copy" && what !== "cut") return false;
      if (!justDid()) return false;
      const chosen = selectionNow();
      const { proceed, data } = clipboardEvent(chosen.target, what, "");
      if (!proceed) {
        if (data.types.length) writeClipboard(data.getData("text/plain"));
        return true;
      }
      if (chosen.text) writeClipboard(chosen.text);
      if (what === "cut" && chosen.field && !chosen.field.readOnly && !chosen.field.disabled) {
        chosen.field.setRangeText("", chosen.field.selectionStart, chosen.field.selectionEnd, "end");
        formChanged(chosen.field);
        chosen.field.dispatchEvent(trusted(new InputEvent("input", { bubbles: true, composed: true, inputType: "deleteByCut" })));
      }
      return true;
    });
    method(Document.prototype, "queryCommandSupported", function queryCommandSupported(name) { return command(name) === "copy" || command(name) === "cut"; });
    method(Document.prototype, "queryCommandEnabled", function queryCommandEnabled(name) { return (command(name) === "copy" || command(name) === "cut") && justDid(); });

    class ClipboardItem {
      #items;
      constructor(items) {
        if (!items || typeof items !== "object" || !Object.keys(items).length) throw new TypeError("Failed to construct 'ClipboardItem': Empty dictionary argument");
        this.#items = { ...items };
      }
      get types() { return Object.keys(this.#items); }
      getType(type) {
        if (!(type in this.#items)) return Promise.reject(new DOMException("The type was not found.", "NotFoundError"));
        return Promise.resolve(this.#items[type]).then((v) => v instanceof Blob ? v : new Blob([v], { type }));
      }
      static supports(type) { return type === "text/plain" || type === "text/html"; }
    }
    const refused = () => Promise.reject(new DOMException("Write permission denied.", "NotAllowedError"));
    class Clipboard extends EventTarget {
      constructor() { super(); throw new TypeError("Illegal constructor"); }
      writeText(text) {
        if (!justDid()) return refused();
        writeClipboard(String(text));
        return Promise.resolve();
      }
      // (The system's clipboard is given text: an item's plain text.)
      write(items) {
        if (!justDid()) return refused();
        return Promise.resolve(Array.from(items || [])).then(async (list) => {
          for (const item of list) if (item.types.includes("text/plain")) writeClipboard(await (await item.getType("text/plain")).text());
        });
      }
      // Reading is asked of the user, for the origin.
      readText() {
        const permissions = globalThis.__solarPermissions;
        return Promise.resolve(permissions ? permissions.request("clipboard-read") : "denied").then((state) => new Promise((resolve, reject) => {
          const no = () => reject(new DOMException("Read permission denied.", "NotAllowedError"));
          if (state !== "granted") { no(); return; }
          readClipboard((text, ok) => (ok ? resolve(text) : no()));
        }));
      }
      read() { return this.readText().then((text) => (text ? [new ClipboardItem({ "text/plain": new Blob([text], { type: "text/plain" }) })] : [])); }
    }
    for (const Interface of [Clipboard, ClipboardItem]) {
      Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
      Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
    }
    Object.defineProperty(navigator, "clipboard", { value: Object.create(Clipboard.prototype), enumerable: true, configurable: true });
  }
  setHelper("listTop", (sel, top) => { stateOf(sel).top = Math.max(0, top | 0); formChanged(sel); });
  // Tab: the focus goes to the next (or, back, the previous) thing the keyboard reaches.
  setHelper("tab", (back) => {
    const tabIndex = (e) => { const n = parseInt(e.getAttribute("tabindex"), 10); return Number.isFinite(n) ? n : null; };
    const tabbable = (e) => {
      if (e instanceof HTMLInputElement && typeOf(e) === "hidden") return false;
      if ((e instanceof HTMLInputElement || e instanceof HTMLButtonElement || e instanceof HTMLSelectElement || e instanceof HTMLTextAreaElement) && disabledNow(e)) return false;
      const ti = tabIndex(e);
      if (ti !== null && ti < 0) return false;
      if (e.localName === "summary" && ti === null && !(e.parentNode instanceof HTMLDetailsElement && e.parentNode.firstElementChild === e)) return false;
      if (e.localName === "area" || e.localName === "a" && !e.hasAttribute("href") && ti === null) return false;
      if (e.hasAttribute("contenteditable") && e.getAttribute("contenteditable") === "false" && ti === null) return false;
      if (e instanceof HTMLInputElement && typeOf(e) === "radio" && e.getAttribute("name")) { const g = groupOf(e).filter((r) => !disabledNow(r)); const on = g.find((r) => r.checked); if ((on || g[0]) !== e) return false; }
      if (e.getClientRects().length === 0) return false;
      const v = getComputedStyle(e).visibility;
      return v !== "hidden" && v !== "collapse";
    };
    const list = Array.from(document.querySelectorAll("a[href], button, input, select, textarea, summary, [tabindex], [contenteditable]")).filter(tabbable);
    const order = list.filter((e) => (tabIndex(e) || 0) > 0).sort((a, b) => tabIndex(a) - tabIndex(b)).concat(list.filter((e) => !((tabIndex(e) || 0) > 0)));
    if (!order.length) return false;
    const cur = document.activeElement;
    let at = cur && cur !== document.body ? order.indexOf(cur) : -1;
    if (at < 0 && cur && cur !== document.body) {
      // The focus is on something the keyboard does not reach: it goes on from where that is in the document.
      const after = order.findIndex((e) => (cur.compareDocumentPosition(e) & Node.DOCUMENT_POSITION_FOLLOWING) !== 0);
      at = back ? (after < 0 ? order.length : after) : (after < 0 ? order.length - 1 : after - 1);
    }
    const next = back ? (at <= 0 ? order.length - 1 : at - 1) : (at + 1) % order.length;
    const target = order[next];
    target.focus();
    if (target instanceof HTMLInputElement && selectionApplies(target)) { const s = stateOf(target); s.start = 0; s.end = target.value.length; formChanged(target); }
    return true;
  });
  const rangeBounds = (e) => {
    const lo = e.hasAttribute("min") ? parseFloat(e.min) || 0 : 0;
    let hi = e.hasAttribute("max") ? parseFloat(e.max) : 100;
    if (!(hi >= lo)) hi = lo;
    const step = parseFloat(e.step) > 0 ? parseFloat(e.step) : 1;
    return { lo, hi, step };
  };
  const decimals = (n) => (String(n).split(".")[1] || "").length;
  const snapTo = (e, v) => {
    const { lo, hi, step } = rangeBounds(e);
    v = lo + Math.round((v - lo) / step) * step;
    v = Math.min(hi, Math.max(lo, v));
    return Number(v.toFixed(Math.max(decimals(step), decimals(lo), 0)));
  };
  const putValue = (e, v) => {
    const st = stateOf(e), text = String(v);
    if (e.value === text) return false;
    st.value = text; st.dirty = true; formChanged(e);
    e.dispatchEvent(trusted(new Event("input", { bubbles: true, composed: true })));
    return true;
  };
  // A range dragged: the thumb is at `fraction` of the way. `final` is the release, which is the change.
  setHelper("range", (e, fraction, final) => {
    if (!(e instanceof HTMLInputElement) || typeOf(e) !== "range" || disabledNow(e)) return false;
    const { lo, hi } = rangeBounds(e), st = stateOf(e);
    if (putValue(e, snapTo(e, lo + (hi - lo) * Math.min(1, Math.max(0, fraction))))) st.moved = true;
    if (final && st.moved) { st.moved = false; e.dispatchEvent(trusted(new Event("change", { bubbles: true }))); }
    return true;
  });
  // Up and down (or left and right) on a range or a number field.
  setHelper("step", (e, dir) => {
    if (!(e instanceof HTMLInputElement) || disabledNow(e) || e.readOnly) return false;
    const t = typeOf(e);
    let v;
    if (t === "range") { const cur = parseFloat(e.value); v = snapTo(e, (Number.isFinite(cur) ? cur : rangeBounds(e).lo) + dir * rangeBounds(e).step); }
    else if (t === "number") {
      const step = parseFloat(e.step) > 0 ? parseFloat(e.step) : 1, cur = parseFloat(e.value);
      v = (Number.isFinite(cur) ? cur : 0) + dir * step;
      if (e.hasAttribute("max") && v > parseFloat(e.max)) v = parseFloat(e.max);
      if (e.hasAttribute("min") && v < parseFloat(e.min)) v = parseFloat(e.min);
      v = Number(v.toFixed(Math.max(decimals(step), decimals(cur), 0)));
    } else return false;
    if (putValue(e, v)) e.dispatchEvent(trusted(new Event("change", { bubbles: true })));
    return true;
  });
  // The arrow keys on a radio button: the one before or after in its group is checked.
  setHelper("radio", (e, dir) => {
    const g = groupOf(e).filter((r) => !disabledNow(r)), i = g.indexOf(e);
    if (i < 0 || g.length < 2) return false;
    const n = g[(i + dir + g.length) % g.length];
    n.focus(); n.click();
    return true;
  });
  setHelper("wheel", (target, x, y, dx, dy) => target.dispatchEvent(new WheelEvent("wheel", { bubbles: true, cancelable: true, composed: true, view: globalThis, clientX: x, clientY: y, deltaX: dx, deltaY: dy, deltaMode: 0 })));
  // The user's selection: setSelectionRange refuses an email or a number input, whose text the user selects and clicks in like any other.
  setHelper("caret", (target, a, b) => {
    if (target instanceof HTMLTextAreaElement || ["text", "search", "tel", "url", "password"].includes(typeOf(target))) target.setSelectionRange(a, b);
    else if (target instanceof HTMLInputElement) { const s = stateOf(target), n = target.value.length; s.start = Math.min(a, n); s.end = Math.min(Math.max(b, s.start), n); s.direction = "none"; }
    formChanged(target);
  });
  setHelper("change", (target) => { target.dispatchEvent(trusted(new Event("change", { bubbles: true }))); });
  setHelper("formMeta", (target) => {
    const base = { disabled: false, readonly: false, checked: false, indeterminate: false, placeholder: "", label: "", value: "", start: 0, end: 0 };
    if (target instanceof HTMLInputElement) {
      const t = typeOf(target), s = clampSel(target);
      let label = "";
      if (t === "submit") label = target.hasAttribute("value") ? target.value : "Submit";
      else if (t === "reset") label = target.hasAttribute("value") ? target.value : "Reset";
      else if (t === "button") label = target.getAttribute("value") || "";
      else if (t === "file") {
        const files = target.files;
        label = "Choose File  " + (files.length === 0 ? "No file chosen" : files.length === 1 ? files[0].name : files.length + " files");
      }
      let fraction = 0;
      if (t === "range") { const lo = target.hasAttribute("min") ? parseFloat(target.min) || 0 : 0, hi = target.hasAttribute("max") ? parseFloat(target.max) : 100, v = parseFloat(target.value); fraction = hi > lo && Number.isFinite(v) ? Math.min(1, Math.max(0, (v - lo) / (hi - lo))) : 0; }
      return Object.assign(base, { fraction, kind: "input", type: t, value: t === "password" ? "\u2022".repeat(target.value.length) : target.value, placeholder: target.placeholder, checked: target.checked, indeterminate: s.indeterminate, label, start: s.start, end: s.end, disabled: disabledNow(target), readonly: target.readOnly });
    }
    if (target instanceof HTMLTextAreaElement) { const s = clampSel(target); return Object.assign(base, { kind: "textarea", type: "textarea", value: target.value, placeholder: target.placeholder, start: s.start, end: s.end, disabled: disabledNow(target), readonly: target.readOnly }); }
    if (target instanceof HTMLSelectElement) {
      resetSelection(target);
      const list = optionsOf(target), o = list.find((x) => x.selected);
      const size = parseInt(target.getAttribute("size"), 10);
      const rows = size > 0 ? size : target.multiple ? 4 : 1;
      // (A group's heading is a row of its own in a list.)
      const rowsOf = []; for (const c of target.children) { if (c instanceof HTMLOptionElement) rowsOf.push(c); else if (c instanceof HTMLOptGroupElement) { rowsOf.push(c); for (const x of c.children) if (x instanceof HTMLOptionElement) rowsOf.push(x); } }
      const packed = rowsOf.map((x) => (x instanceof HTMLOptGroupElement ? 4 | (x.hasAttribute("disabled") ? 2 : 0) : (x.selected ? 1 : 0) | (x.hasAttribute("disabled") || (x.parentNode instanceof HTMLOptGroupElement && x.parentNode.hasAttribute("disabled")) ? 2 : 0) | (x.parentNode instanceof HTMLOptGroupElement ? 8 : 0)) + "\x1f" + (x instanceof HTMLOptGroupElement ? x.getAttribute("label") || "" : x.label)).join("\x1e");
      const st = stateOf(target);
      return Object.assign(base, { kind: "select", type: target.type, value: target.value, label: o ? o.label : "", disabled: disabledNow(target), rows, top: st.top || 0, multiple: target.multiple, options: packed });
    }
    if (target instanceof HTMLButtonElement) return Object.assign(base, { kind: "button", type: target.type, disabled: disabledNow(target) });
    return null;
  });
  delete globalThis.__solarSetHelper;
  delete globalThis.__solarFormChanged;
  delete globalThis.__solarSubmitPost;
  delete globalThis.__solarNavigationPolicy;
})();
)JS";

}  // namespace

// Defined here so JsHtml.cpp can evaluate it without knowing its size.
const char* FormScript() {
  static const std::string full = [] {
    std::string script = kFormScript;
    const std::string marker = "  delete globalThis.__solarSetHelper;";
    script.insert(script.find(marker), kValidityScript);
    return script;
  }();
  return full.c_str();
}

}  // namespace solar::html
