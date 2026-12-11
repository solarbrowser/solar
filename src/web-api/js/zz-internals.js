// ElementInternals (https://html.spec.whatwg.org/multipage/custom-elements.html#element-internals): what a custom element has of its own that its page cannot reach: its shadow root,
// its place in a form (value, validity, labels), its states (:state()) and its default accessibility.
(() => {
  "use strict";
  if (typeof window === "undefined" || typeof customElements !== "object" || typeof HTMLElement !== "function") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  const key = Symbol("internals");
  const records = new WeakMap();  // element -> record
  const associated = [];          // WeakRefs of form-associated elements

  const shadows = new WeakMap();
  const attachShadow = Element.prototype.attachShadow;
  define(Element.prototype, "attachShadow", { attachShadow(init) { const root = attachShadow.call(this, init); shadows.set(this, root); return root; } }.attachShadow);

  const FLAGS = ["valueMissing", "typeMismatch", "patternMismatch", "tooLong", "tooShort", "rangeUnderflow", "rangeOverflow", "stepMismatch", "badInput", "customError"];
  const validityOf = (record) => {
    const object = Object.create(typeof ValidityState === "function" ? ValidityState.prototype : Object.prototype);
    for (const flag of FLAGS) Object.defineProperty(object, flag, { get: () => !!record.flags[flag], enumerable: true });
    Object.defineProperty(object, "valid", { get: () => !FLAGS.some((flag) => record.flags[flag]), enumerable: true });
    return object;
  };

  const formOf = (element) => {
    const id = element.getAttribute("form");
    if (id !== null) { const form = element.ownerDocument.getElementById(id); return form instanceof HTMLFormElement ? form : null; }
    return element.parentElement ? element.parentElement.closest("form") : null;
  };
  const disabled = (element) => element.hasAttribute("disabled") || !!element.closest("fieldset[disabled]");

  class CustomStateSet {
    #element; #states = new Set();
    constructor(token, element) { if (token !== key) illegal(); this.#element = element; }
    #reflect() { if (this.#states.size) this.#element.setAttribute("data-solar-state", [...this.#states].join(" ")); else this.#element.removeAttribute("data-solar-state"); }
    get size() { return this.#states.size; }
    add(state) { this.#states.add(String(state)); this.#reflect(); return this; }
    delete(state) { const had = this.#states.delete(String(state)); if (had) this.#reflect(); return had; }
    clear() { if (!this.#states.size) return; this.#states.clear(); this.#reflect(); }
    has(state) { return this.#states.has(String(state)); }
    forEach(callback, thisArg) { this.#states.forEach((value) => callback.call(thisArg, value, value, this)); }
    values() { return this.#states.values(); }
    keys() { return this.#states.values(); }
    entries() { return this.#states.entries(); }
  }
  define(CustomStateSet.prototype, Symbol.iterator, CustomStateSet.prototype.values);

  const ARIA = ["role", "ariaAtomic", "ariaAutoComplete", "ariaBusy", "ariaChecked", "ariaColCount", "ariaColIndex", "ariaColSpan", "ariaCurrent", "ariaDescription", "ariaDisabled", "ariaExpanded", "ariaHasPopup",
    "ariaHidden", "ariaInvalid", "ariaKeyShortcuts", "ariaLabel", "ariaLevel", "ariaLive", "ariaModal", "ariaMultiLine", "ariaMultiSelectable", "ariaOrientation", "ariaPlaceholder", "ariaPosInSet", "ariaPressed",
    "ariaReadOnly", "ariaRelevant", "ariaRequired", "ariaRoleDescription", "ariaRowCount", "ariaRowIndex", "ariaRowSpan", "ariaSelected", "ariaSetSize", "ariaSort", "ariaValueMax", "ariaValueMin", "ariaValueNow", "ariaValueText"];

  class ElementInternals {
    #element; #record;
    constructor(token, element, record) { if (token !== key) illegal(); this.#element = element; this.#record = record; }
    #formOnly() { if (!this.#record.formAssociated) throw new DOMException("The target element is not a form-associated custom element.", "NotSupportedError"); }
    get shadowRoot() { return shadows.get(this.#element) || null; }
    get states() { return this.#record.states; }
    get form() { this.#formOnly(); return formOf(this.#element); }
    get labels() {
      this.#formOnly();
      const element = this.#element;
      const list = [...element.getRootNode().querySelectorAll("label")].filter((label) => (label.htmlFor ? label.htmlFor === element.id : label.contains(element)));
      list.item = (i) => list[i] || null;
      return list;
    }
    setFormValue(value, state) {
      this.#formOnly();
      this.#record.value = value === undefined ? null : value;
      this.#record.state = state === undefined ? this.#record.value : state;
    }
    setValidity(flags, message, anchor) {
      this.#formOnly();
      if (flags === undefined || flags === null) throw new TypeError("Failed to execute 'setValidity' on 'ElementInternals': 1 argument required.");
      const set = {};
      for (const flag of FLAGS) set[flag] = !!flags[flag];
      const invalid = FLAGS.some((flag) => set[flag]);
      if (invalid && (message === undefined || message === "")) throw new TypeError("Failed to execute 'setValidity' on 'ElementInternals': The second argument should not be empty if one or more members of the first argument are true.");
      if (anchor !== undefined && !this.#element.contains(anchor) && !(this.shadowRoot && this.shadowRoot.contains(anchor))) throw new DOMException("The anchor is not a shadow-including descendant.", "NotFoundError");
      this.#record.flags = set;
      this.#record.message = invalid ? String(message) : "";
    }
    get willValidate() { this.#formOnly(); return !disabled(this.#element) && !this.#element.hasAttribute("readonly") && !this.#element.closest("datalist"); }
    get validity() { this.#formOnly(); return this.#record.validity; }
    get validationMessage() { this.#formOnly(); return this.willValidate ? this.#record.message : ""; }
    checkValidity() {
      if (!this.willValidate || this.#record.validity.valid) return true;
      this.#element.dispatchEvent(new Event("invalid", { cancelable: true }));
      return false;
    }
    reportValidity() { return this.checkValidity(); }
  }
  for (const name of ARIA) {
    const slot = "aria:" + name;
    Object.defineProperty(ElementInternals.prototype, name, {
      get() { const record = records.get(this.__element); return record && slot in record ? record[slot] : null; },
      set(value) { const record = records.get(this.__element); if (record) record[slot] = value === null ? null : String(value); },
      enumerable: true, configurable: true,
    });
  }
  for (const [name, C] of [["ElementInternals", ElementInternals], ["CustomStateSet", CustomStateSet]]) {
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
  }

  define(HTMLElement.prototype, "attachInternals", { attachInternals() {
    const refuse = (message) => { throw new DOMException("Failed to execute 'attachInternals' on 'HTMLElement': " + message, "NotSupportedError"); };
    const definition = this.localName.includes("-") ? customElements.get(this.localName) : undefined;
    if (!definition) refuse("Unable to attach ElementInternals to a customized built-in element or an element that is not defined.");
    if (definition.disabledFeatures && [...definition.disabledFeatures].includes("internals")) refuse("ElementInternals is disabled by disabledFeatures static field.");
    if (records.has(this)) refuse("ElementInternals for the specified element was already attached.");
    const record = { formAssociated: !!definition.formAssociated, value: null, state: null, flags: {}, message: "", states: null, validity: null };
    record.states = new CustomStateSet(key, this);
    record.validity = validityOf(record);
    records.set(this, record);
    const internals = new ElementInternals(key, this, record);
    Object.defineProperty(internals, "__element", { value: this });
    if (record.formAssociated) {
      associated.push(new WeakRef(this));
      queueMicrotask(() => { const form = formOf(this); if (form && typeof this.formAssociatedCallback === "function") this.formAssociatedCallback(form); });
    }
    return internals;
  } }.attachInternals);

  const membersOf = (form) => {
    const out = [];
    for (let i = associated.length - 1; i >= 0; i--) {
      const element = associated[i].deref();
      if (!element) associated.splice(i, 1);
      else if (element.isConnected && formOf(element) === form) out.unshift(element);
    }
    return out;
  };
  // (The form's entry list is what the formdata event carries, which the page's listeners are told of after the document's capture.)
  document.addEventListener("formdata", (event) => {
    for (const element of membersOf(event.target)) {
      const record = records.get(element), name = element.getAttribute("name");
      if (disabled(element) || record.value === null) continue;
      if (typeof FormData === "function" && record.value instanceof FormData) for (const [entry, value] of record.value) event.formData.append(entry, value);
      else if (name) event.formData.append(name, record.value);
    }
  }, true);
  document.addEventListener("reset", (event) => {
    const members = membersOf(event.target);
    queueMicrotask(() => { if (!event.defaultPrevented) for (const element of members) if (typeof element.formResetCallback === "function") element.formResetCallback(); });
  }, true);
})();
