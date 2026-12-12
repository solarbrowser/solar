// Trusted Types (https://w3c.github.io/trusted-types/): policies make the TrustedHTML, TrustedScript and TrustedScriptURL values a page hands to the sinks, which here take any string,
// since no policy of the page's content security is enforced.
(() => {
  "use strict";
  if (typeof window === "undefined" || "trustedTypes" in globalThis) return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const key = Symbol("trusted");
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  const types = {};
  for (const name of ["TrustedHTML", "TrustedScript", "TrustedScriptURL"]) {
    const C = { [name]: class {
      #value;
      constructor(token, value) { if (token !== key) illegal(); this.#value = value; }
      toString() { return this.#value; }
      toJSON() { return this.#value; }
      static is(object) { return typeof object === "object" && object !== null && #value in object; }
      static text(object) { return object.#value; }
    } }[name];
    const { is, text } = C;
    delete C.is;
    delete C.text;
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    types[name] = { C, is, text };
    define(globalThis, name, C);
  }
  // What eval of an object asks the program for (src/html/Csp.cpp): a TrustedScript is code, any other object is handed back.
  globalThis.__solarSetHelper?.("codeForEval", (object) => (types.TrustedScript.is(object) ? types.TrustedScript.text(object) : null));
  const names = new Set();
  let defaultPolicy = null;
  class TrustedTypePolicy {
    #rules; #name;
    constructor(token, name, rules) { if (token !== key) illegal(); this.#name = name; this.#rules = rules; }
    get name() { return this.#name; }
    #make(kind, method, input, rest) {
      const rule = this.#rules[method];
      if (typeof rule !== "function") throw new TypeError("Failed to execute '" + method + "' on 'TrustedTypePolicy': Policy " + this.#name + "'s TrustedTypePolicyOptions did not specify a '" + method + "' member.");
      const made = rule(String(input), ...rest);
      return new types[kind].C(key, made === null || made === undefined ? "" : String(made));
    }
    createHTML(input, ...rest) { return this.#make("TrustedHTML", "createHTML", input, rest); }
    createScript(input, ...rest) { return this.#make("TrustedScript", "createScript", input, rest); }
    createScriptURL(input, ...rest) { return this.#make("TrustedScriptURL", "createScriptURL", input, rest); }
  }
  const empty = Object.fromEntries(Object.keys(types).map((kind) => [kind, new types[kind].C(key, "")]));
  const HTML_SINKS = { innerhtml: "TrustedHTML", outerhtml: "TrustedHTML", srcdoc: "TrustedHTML" };
  const attributeType = (tag, attribute) => {
    if (/^on/.test(attribute)) return "TrustedScript";
    if (tag === "iframe" && attribute === "srcdoc") return "TrustedHTML";
    if (tag === "script" && attribute === "src") return "TrustedScriptURL";
    if (tag === "object" && (attribute === "data" || attribute === "codebase")) return "TrustedScriptURL";
    if (tag === "embed" && attribute === "src") return "TrustedScriptURL";
    return null;
  };
  class TrustedTypePolicyFactory {
    constructor(token) { if (token !== key) illegal(); }
    createPolicy(name, options = {}) {
      name = String(name);
      if (name === "default" && defaultPolicy) throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy with name \"default\" already exists.");
      const rules = {};
      for (const method of ["createHTML", "createScript", "createScriptURL"]) if (typeof options[method] === "function") rules[method] = options[method];
      const policy = new TrustedTypePolicy(key, name, rules);
      if (name === "default") defaultPolicy = policy;
      names.add(name);
      return policy;
    }
    isHTML(value) { return types.TrustedHTML.is(value); }
    isScript(value) { return types.TrustedScript.is(value); }
    isScriptURL(value) { return types.TrustedScriptURL.is(value); }
    get emptyHTML() { return empty.TrustedHTML; }
    get emptyScript() { return empty.TrustedScript; }
    get defaultPolicy() { return defaultPolicy; }
    getAttributeType(tagName, attribute) { return attributeType(String(tagName).toLowerCase(), String(attribute).toLowerCase()); }
    getPropertyType(tagName, property) {
      const name = String(property);
      return HTML_SINKS[name.toLowerCase()] || (/^(script)$/i.test(tagName) && /^(text|textContent|innerText)$/.test(name) ? "TrustedScript" : attributeType(String(tagName).toLowerCase(), name.toLowerCase()));
    }
  }
  for (const [name, C] of [["TrustedTypePolicy", TrustedTypePolicy], ["TrustedTypePolicyFactory", TrustedTypePolicyFactory]]) {
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
  }
  const factory = new TrustedTypePolicyFactory(key);
  Object.defineProperty(globalThis, "trustedTypes", { get() { return factory; }, enumerable: true, configurable: true });
})();
