// The SVG DOM types (https://svgwg.org/svg2-draft/types.html) other than lengths (svg-lengths.js): numbers, angles, transforms, point and other lists, viewBox, preserveAspectRatio, the
// enumerations, and the geometry of paths. Each is over its attribute, which is the one place a value is kept.
(() => {
  "use strict";
  if (typeof SVGElement !== "function" || typeof SVGSVGElement !== "function" || typeof document === "undefined") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const token = Symbol("svg");
  const illegal = () => { throw new TypeError("Illegal constructor"); };
  const readOnlyError = () => new DOMException("The object is read-only.", "NoModificationAllowedError");
  const getter = (proto, name, get, set) => Object.defineProperty(proto, name, { get, set, enumerable: true, configurable: true });
  const interfaceOf = (name) => {
    const C = { [name]: class { constructor(t) { if (t !== token) illegal(); } } }[name];
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    define(globalThis, name, C);
    return C;
  };
  const constantsOn = (C, constants) => {
    for (const [name, value] of Object.entries(constants)) {
      Object.defineProperty(C, name, { value, enumerable: true });
      Object.defineProperty(C.prototype, name, { value, enumerable: true });
    }
  };
  const finite = (v) => { v = Number(v); if (!Number.isFinite(v)) throw new TypeError("The provided float value is non-finite."); return v; };
  const numbers = (text) => (String(text).match(/[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?/g) || []).map(Number);

  // ---- SVGNumber, SVGAngle ----
  const SVGNumber = interfaceOf("SVGNumber");
  const cells = new WeakMap();  // a value object -> { get, set }
  const cell = (C, get, set) => { const o = new C(token); cells.set(o, { get, set }); return o; };
  getter(SVGNumber.prototype, "value", function () { return cells.get(this).get(); }, function (v) { const c = cells.get(this); if (!c.set) throw readOnlyError(); c.set(finite(v)); });
  const freeNumber = (value = 0) => { let held = value; return cell(SVGNumber, () => held, (v) => { held = v; }); };

  const SVGAngle = interfaceOf("SVGAngle");
  constantsOn(SVGAngle, { SVG_ANGLETYPE_UNKNOWN: 0, SVG_ANGLETYPE_UNSPECIFIED: 1, SVG_ANGLETYPE_DEG: 2, SVG_ANGLETYPE_RAD: 3, SVG_ANGLETYPE_GRAD: 4 });
  const ANGLE_UNITS = ["", "", "deg", "rad", "grad"];
  const ANGLE_FACTOR = [1, 1, 1, 180 / Math.PI, 0.9];
  const parseAngle = (text) => {
    const m = /^\s*([+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?)\s*(deg|rad|grad)?\s*$/.exec(String(text));
    return m ? { number: Number(m[1]), unit: m[2] ? ANGLE_UNITS.indexOf(m[2]) : 1 } : null;
  };
  const angle = (get, set) => cell(SVGAngle, get, set);
  const angleParts = (a) => cells.get(a).get();
  const putAngle = (a, number, unit) => { const c = cells.get(a); if (!c.set) throw readOnlyError(); c.set({ number, unit }); };
  getter(SVGAngle.prototype, "unitType", function () { return angleParts(this).unit; });
  getter(SVGAngle.prototype, "value", function () { const a = angleParts(this); return a.number * ANGLE_FACTOR[a.unit]; }, function (v) { const a = angleParts(this); putAngle(this, finite(v) / ANGLE_FACTOR[a.unit], a.unit); });
  getter(SVGAngle.prototype, "valueInSpecifiedUnits", function () { return angleParts(this).number; }, function (v) { putAngle(this, finite(v), angleParts(this).unit); });
  getter(SVGAngle.prototype, "valueAsString", function () { const a = angleParts(this); return a.number + ANGLE_UNITS[a.unit]; }, function (text) {
    const a = parseAngle(text);
    if (!a) throw new DOMException("The value provided is invalid.", "SyntaxError");
    putAngle(this, a.number, a.unit);
  });
  define(SVGAngle.prototype, "newValueSpecifiedUnits", function newValueSpecifiedUnits(unit, value) {
    unit >>>= 0;
    if (unit < 1 || unit > 4) throw new DOMException("Invalid unit type.", "NotSupportedError");
    putAngle(this, finite(value), unit);
  });
  define(SVGAngle.prototype, "convertToSpecifiedUnits", function convertToSpecifiedUnits(unit) {
    unit >>>= 0;
    if (unit < 1 || unit > 4) throw new DOMException("Invalid unit type.", "NotSupportedError");
    const a = angleParts(this);
    putAngle(this, (a.number * ANGLE_FACTOR[a.unit]) / ANGLE_FACTOR[unit], unit);
  });
  const freeAngle = () => { let held = { number: 0, unit: 1 }; return angle(() => held, (v) => { held = v; }); };

  // ---- SVGTransform ----
  const SVGTransform = interfaceOf("SVGTransform");
  constantsOn(SVGTransform, { SVG_TRANSFORM_UNKNOWN: 0, SVG_TRANSFORM_MATRIX: 1, SVG_TRANSFORM_TRANSLATE: 2, SVG_TRANSFORM_SCALE: 3, SVG_TRANSFORM_ROTATE: 4, SVG_TRANSFORM_SKEWX: 5, SVG_TRANSFORM_SKEWY: 6 });
  const TRANSFORMS = ["", "matrix", "translate", "scale", "rotate", "skewX", "skewY"];
  const transforms = new WeakMap();  // SVGTransform -> { type, args, owner }
  const transform = (type, args, owner = null) => { const t = new SVGTransform(token); transforms.set(t, { type, args, owner }); return t; };
  const transformText = (t) => { const s = transforms.get(t); return TRANSFORMS[s.type] + "(" + s.args.join(" ") + ")"; };
  const matrixOf = (t) => {
    const { type, args } = transforms.get(t);
    const [a = 0, b, c, d, e, f] = args;
    const m = new DOMMatrix();
    if (type === 1) return new DOMMatrix([a, b, c, d, e, f]);
    if (type === 2) return m.translateSelf(a, b || 0);
    if (type === 3) return m.scaleSelf(a, b === undefined ? a : b);
    if (type === 4) { if (args.length > 1) return m.translateSelf(b, c).rotateSelf(a).translateSelf(-b, -c); return m.rotateSelf(a); }
    if (type === 5) return m.skewXSelf(a);
    if (type === 6) return m.skewYSelf(a);
    return m;
  };
  getter(SVGTransform.prototype, "type", function () { return transforms.get(this).type; });
  getter(SVGTransform.prototype, "angle", function () { const s = transforms.get(this); return s.type >= 4 ? s.args[0] : 0; });
  getter(SVGTransform.prototype, "matrix", function () { return matrixOf(this); });
  const setTransform = (t, type, args) => {
    const s = transforms.get(t);
    if (s.owner && s.owner.readOnly) throw readOnlyError();
    s.type = type;
    s.args = args.map(finite);
    if (s.owner) s.owner.write();
  };
  define(SVGTransform.prototype, "setMatrix", function setMatrix(m = {}) { setTransform(this, 1, [m.a ?? 1, m.b ?? 0, m.c ?? 0, m.d ?? 1, m.e ?? 0, m.f ?? 0]); });
  define(SVGTransform.prototype, "setTranslate", function setTranslate(x, y) { setTransform(this, 2, [x, y]); });
  define(SVGTransform.prototype, "setScale", function setScale(x, y) { setTransform(this, 3, [x, y]); });
  define(SVGTransform.prototype, "setRotate", function setRotate(a, x, y) { setTransform(this, 4, [a, x, y]); });
  define(SVGTransform.prototype, "setSkewX", function setSkewX(a) { setTransform(this, 5, [a]); });
  define(SVGTransform.prototype, "setSkewY", function setSkewY(a) { setTransform(this, 6, [a]); });
  const parseTransforms = (text) => {
    const out = [];
    for (const m of String(text).matchAll(/(matrix|translate|scale|rotate|skewX|skewY)\s*\(([^)]*)\)/g)) out.push({ type: TRANSFORMS.indexOf(m[1]), args: numbers(m[2]) });
    return out;
  };

  // ---- Lists ----
  // A list over an attribute: it is read again when the attribute is another text than the one it was made from, so its items stay the same objects while nothing else writes it.
  const lists = new WeakMap();
  const state = (list) => {
    const s = lists.get(list);
    if (!s) throw new TypeError("Illegal invocation");
    const text = s.element.getAttribute(s.name) || "";
    if (text !== s.text) { s.text = text; s.items = s.kind.parse(text, s); }
    return s;
  };
  const writable = (list) => { const s = state(list); if (s.readOnly) throw readOnlyError(); return s; };
  const listOf = (C, kind, element, name, readOnly) => {
    const list = new C(token);
    const s = { element, name, kind, readOnly, text: null, items: [] };
    s.write = () => { s.text = s.items.map(kind.text).join(kind.separator); element.setAttribute(name, s.text); };
    lists.set(list, s);
    return new Proxy(list, {
      get(target, key) {
        if (typeof key === "string" && /^\d+$/.test(key)) return state(target).items[Number(key)];
        const value = Reflect.get(target, key, target);
        return typeof value === "function" && key !== "constructor" ? value.bind(target) : value;
      },
      set(target, key, value) {
        if (typeof key === "string" && /^\d+$/.test(key)) { target.replaceItem(value, Number(key)); return true; }
        return Reflect.set(target, key, value, target);
      },
      has(target, key) { return typeof key === "string" && /^\d+$/.test(key) ? Number(key) < state(target).items.length : Reflect.has(target, key); },
    });
  };
  const listInterface = (name) => {
    const C = interfaceOf(name);
    getter(C.prototype, "length", function () { return state(this).items.length; });
    getter(C.prototype, "numberOfItems", function () { return state(this).items.length; });
    const method = (key, fn) => define(C.prototype, key, { [key](...args) { return fn.apply(this, args); } }[key]);
    const at = (s, index) => { index >>>= 0; if (index >= s.items.length) throw new DOMException("The index is not in the allowed range.", "IndexSizeError"); return index; };
    method("clear", function () { const s = writable(this); s.items = []; s.write(); });
    method("initialize", function (item) { const s = writable(this); s.items = [s.kind.adopt(item, s)]; s.write(); return s.items[0]; });
    method("getItem", function (index) { const s = state(this); return s.items[at(s, index)]; });
    method("insertItemBefore", function (item, index) { const s = writable(this), made = s.kind.adopt(item, s); s.items.splice(Math.min(index >>> 0, s.items.length), 0, made); s.write(); return made; });
    method("replaceItem", function (item, index) { const s = writable(this), i = at(s, index), made = s.kind.adopt(item, s); s.items[i] = made; s.write(); return made; });
    method("removeItem", function (index) { const s = writable(this), removed = s.items.splice(at(s, index), 1)[0]; s.write(); return removed; });
    method("appendItem", function (item) { const s = writable(this), made = s.kind.adopt(item, s); s.items.push(made); s.write(); return made; });
    define(C.prototype, Symbol.iterator, function* () { yield* state(this).items; });
    return C;
  };
  const SVGNumberList = listInterface("SVGNumberList");
  const SVGLengthList = listInterface("SVGLengthList");
  const SVGPointList = listInterface("SVGPointList");
  const SVGStringList = listInterface("SVGStringList");
  const SVGTransformList = listInterface("SVGTransformList");
  define(SVGTransformList.prototype, "createSVGTransformFromMatrix", function createSVGTransformFromMatrix(m = {}) { const t = transform(1, [1, 0, 0, 1, 0, 0]); t.setMatrix(m); return t; });
  define(SVGTransformList.prototype, "consolidate", function consolidate() {
    const s = writable(this);
    if (!s.items.length) return null;
    const m = s.items.reduce((all, t) => all.multiplySelf(matrixOf(t)), new DOMMatrix());
    s.items = [transform(1, [m.a, m.b, m.c, m.d, m.e, m.f], s)];
    s.write();
    return s.items[0];
  });

  const numberKind = {
    separator: " ",
    parse: (text, s) => numbers(text).map((v) => ownedNumber(v, s)),
    adopt: (item, s) => { if (!(item instanceof SVGNumber)) throw new TypeError("The value is not of type 'SVGNumber'."); return ownedNumber(item.value, s); },
    text: (item) => String(item.value),
  };
  const ownedNumber = (value, s) => { let held = value; return cell(SVGNumber, () => held, (v) => { if (s.readOnly) throw readOnlyError(); held = v; s.write(); }); };
  const lengthText = (item) => item.valueAsString;
  const lengthKind = {
    separator: " ",
    // (A length of a list is an SVGLength of a rect of its own, whose attribute is the item.)
    parse: (text, s) => String(text).split(/[\s,]+/).filter(Boolean).map((part) => ownedLength(part, s)),
    adopt: (item, s) => { if (typeof SVGLength !== "function" || !(item instanceof SVGLength)) throw new TypeError("The value is not of type 'SVGLength'."); return ownedLength(item.valueAsString, s); },
    text: lengthText,
  };
  const scratch = () => document.createElementNS("http://www.w3.org/2000/svg", "rect");
  const ownedLength = (text, s) => {
    const holder = scratch();
    holder.setAttribute("x", text);
    const length = holder.x.baseVal;
    new MutationObserver(() => { if (!s.readOnly) s.write(); }).observe(holder, { attributes: true });
    return length;
  };
  const points = new WeakMap();
  const point = (x, y, s) => {
    const made = new DOMPoint(x, y);
    if (!s || s.readOnly) return made;
    for (const key of ["x", "y"]) {
      let held = made[key];
      Object.defineProperty(made, key, { get: () => held, set: (v) => { held = finite(v); s.write(); }, enumerable: true, configurable: true });
    }
    points.set(made, s);
    return made;
  };
  const pointKind = {
    separator: " ",
    parse: (text, s) => { const n = numbers(text), out = []; for (let i = 0; i + 1 < n.length; i += 2) out.push(point(n[i], n[i + 1], s)); return out; },
    adopt: (item, s) => { if (!item || typeof item.x !== "number") throw new TypeError("The value is not a point."); return point(item.x, item.y, s); },
    text: (p) => p.x + "," + p.y,
  };
  const stringKind = (separator) => ({
    separator,
    parse: (text) => String(text).split(separator === "," ? /\s*,\s*/ : /\s+/).map((v) => v.trim()).filter(Boolean),
    adopt: (item) => String(item),
    text: (v) => v,
  });
  const transformKind = {
    separator: " ",
    parse: (text, s) => parseTransforms(text).map((t) => transform(t.type, t.args, s)),
    adopt: (item, s) => {
      if (!(item instanceof SVGTransform)) throw new TypeError("The value is not of type 'SVGTransform'.");
      const from = transforms.get(item);
      // (One that is in no list yet goes into this one as it is; one that is in a list is copied.)
      if (!from.owner) { from.owner = s; return item; }
      return transform(from.type, from.args.slice(), s);
    },
    text: transformText,
  };

  // ---- Animated values: the base value is the attribute, and nothing here animates, so the animated value reads the same. ----
  const animatedOf = (name) => {
    const C = interfaceOf(name);
    const held = new WeakMap();
    getter(C.prototype, "baseVal", function () { return held.get(this).base.get(); }, function (v) { const b = held.get(this).base; if (!b.set) throw readOnlyError(); b.set(v); });
    getter(C.prototype, "animVal", function () { return held.get(this).anim.get(); });
    return (base, anim) => { const a = new C(token); held.set(a, { base, anim: anim || base }); return a; };
  };
  const animatedNumber = animatedOf("SVGAnimatedNumber");
  const animatedInteger = animatedOf("SVGAnimatedInteger");
  const animatedBoolean = animatedOf("SVGAnimatedBoolean");
  const animatedEnumeration = animatedOf("SVGAnimatedEnumeration");
  const animatedString = animatedOf("SVGAnimatedString");
  const animatedRect = animatedOf("SVGAnimatedRect");
  const animatedAngle = animatedOf("SVGAnimatedAngle");
  const animatedPreserve = animatedOf("SVGAnimatedPreserveAspectRatio");
  const animatedNumberList = animatedOf("SVGAnimatedNumberList");
  const animatedLengthList = animatedOf("SVGAnimatedLengthList");
  const animatedTransformList = animatedOf("SVGAnimatedTransformList");

  // ---- viewBox ----
  const SVGRect = globalThis.DOMRect;
  const rectOf = (element, readOnly) => {
    const read = () => { const n = numbers(element.getAttribute("viewBox") || ""); return n.length === 4 ? n : null; };
    if (!read()) return null;
    const rect = new SVGRect(...read());
    for (const [i, key] of ["x", "y", "width", "height"].entries()) {
      Object.defineProperty(rect, key, {
        get: () => (read() || [0, 0, 0, 0])[i],
        set: (v) => { if (readOnly) throw readOnlyError(); const n = read() || [0, 0, 0, 0]; n[i] = finite(v); element.setAttribute("viewBox", n.join(" ")); },
        enumerable: true, configurable: true,
      });
    }
    return rect;
  };

  // ---- preserveAspectRatio ----
  const SVGPreserveAspectRatio = interfaceOf("SVGPreserveAspectRatio");
  const ALIGN = ["", "none", "xMinYMin", "xMidYMin", "xMaxYMin", "xMinYMid", "xMidYMid", "xMaxYMid", "xMinYMax", "xMidYMax", "xMaxYMax"];
  constantsOn(SVGPreserveAspectRatio, { SVG_PRESERVEASPECTRATIO_UNKNOWN: 0, SVG_PRESERVEASPECTRATIO_NONE: 1, SVG_PRESERVEASPECTRATIO_XMINYMIN: 2, SVG_PRESERVEASPECTRATIO_XMIDYMIN: 3, SVG_PRESERVEASPECTRATIO_XMAXYMIN: 4,
    SVG_PRESERVEASPECTRATIO_XMINYMID: 5, SVG_PRESERVEASPECTRATIO_XMIDYMID: 6, SVG_PRESERVEASPECTRATIO_XMAXYMID: 7, SVG_PRESERVEASPECTRATIO_XMINYMAX: 8, SVG_PRESERVEASPECTRATIO_XMIDYMAX: 9, SVG_PRESERVEASPECTRATIO_XMAXYMAX: 10,
    SVG_MEETORSLICE_UNKNOWN: 0, SVG_MEETORSLICE_MEET: 1, SVG_MEETORSLICE_SLICE: 2 });
  const preserve = new WeakMap();
  const readPreserve = (o) => {
    const { element } = preserve.get(o);
    const [align = "", second = ""] = (element.getAttribute("preserveAspectRatio") || "").trim().replace(/^defer\s+/, "").split(/\s+/);
    return { align: Math.max(ALIGN.indexOf(align), 0) || 7 - 1, slice: second === "slice" ? 2 : 1 };
  };
  const writePreserve = (o, align, slice) => {
    const s = preserve.get(o);
    if (s.readOnly) throw readOnlyError();
    s.element.setAttribute("preserveAspectRatio", ALIGN[align] + (align === 1 ? "" : slice === 2 ? " slice" : " meet"));
  };
  getter(SVGPreserveAspectRatio.prototype, "align", function () { return readPreserve(this).align; }, function (v) {
    v >>>= 0;
    if (v < 1 || v > 10) throw new DOMException("Invalid value.", "NotSupportedError");
    writePreserve(this, v, readPreserve(this).slice);
  });
  getter(SVGPreserveAspectRatio.prototype, "meetOrSlice", function () { return readPreserve(this).slice; }, function (v) {
    v >>>= 0;
    if (v < 1 || v > 2) throw new DOMException("Invalid value.", "NotSupportedError");
    writePreserve(this, readPreserve(this).align, v);
  });
  const preserveOf = (element, readOnly) => { const o = new SVGPreserveAspectRatio(token); preserve.set(o, { element, readOnly }); return o; };

  // ---- The properties of elements ----
  const made = new WeakMap();  // element -> Map(property -> object)
  const kept = (element, property, make) => {
    let byName = made.get(element);
    if (!byName) { byName = new Map(); made.set(element, byName); }
    if (!byName.has(property)) byName.set(property, make(element));
    return byName.get(property);
  };
  const put = (interfaceName, property, make) => {
    const C = globalThis[interfaceName];
    if (typeof C !== "function" || Object.prototype.hasOwnProperty.call(C.prototype, property)) return;
    getter(C.prototype, property, Object.getOwnPropertyDescriptor({ get [property]() { return kept(this, property, make); } }, property).get);
  };
  const listProperty = (interfaceName, property, C, kind, attribute, wrap) => put(interfaceName, property, (element) => {
    const base = listOf(C, kind, element, attribute, false), anim = listOf(C, kind, element, attribute, true);
    return wrap ? wrap({ get: () => base }, { get: () => anim }) : base;
  });
  const constant = (object) => ({ get: () => object });

  put("SVGElement", "className", (element) => animatedString(
    { get: () => element.getAttribute("class") || "", set: (v) => element.setAttribute("class", String(v)) },
    { get: () => element.getAttribute("class") || "" }));
  for (const interfaceName of ["SVGAElement", "SVGImageElement", "SVGUseElement", "SVGPatternElement", "SVGGradientElement", "SVGFilterElement", "SVGScriptElement", "SVGTextPathElement", "SVGFEImageElement", "SVGMPathElement"]) {
    put(interfaceName, "href", (element) => {
      const get = () => element.getAttribute("href") ?? element.getAttributeNS("http://www.w3.org/1999/xlink", "href") ?? "";
      return animatedString({ get, set: (v) => element.setAttribute("href", String(v)) }, { get });
    });
  }
  put("SVGAElement", "target", (element) => animatedString({ get: () => element.getAttribute("target") || "", set: (v) => element.setAttribute("target", String(v)) }));
  for (const interfaceName of ["SVGSVGElement", "SVGSymbolElement", "SVGMarkerElement", "SVGPatternElement", "SVGViewElement"]) {
    put(interfaceName, "viewBox", (element) => { let base, anim; return animatedRect({ get: () => (base = base || rectOf(element, false)) }, { get: () => (anim = anim || rectOf(element, true)) }); });
  }
  for (const interfaceName of ["SVGSVGElement", "SVGSymbolElement", "SVGMarkerElement", "SVGPatternElement", "SVGViewElement", "SVGImageElement", "SVGFEImageElement"]) {
    put(interfaceName, "preserveAspectRatio", (element) => animatedPreserve(constant(preserveOf(element, false)), constant(preserveOf(element, true))));
  }
  listProperty("SVGGraphicsElement", "transform", SVGTransformList, transformKind, "transform", animatedTransformList);
  listProperty("SVGClipPathElement", "transform", SVGTransformList, transformKind, "transform", animatedTransformList);
  listProperty("SVGGradientElement", "gradientTransform", SVGTransformList, transformKind, "gradientTransform", animatedTransformList);
  listProperty("SVGPatternElement", "patternTransform", SVGTransformList, transformKind, "patternTransform", animatedTransformList);
  for (const interfaceName of ["SVGPolygonElement", "SVGPolylineElement"]) {
    listProperty(interfaceName, "points", SVGPointList, pointKind, "points");
    put(interfaceName, "animatedPoints", (element) => listOf(SVGPointList, pointKind, element, "points", true));
  }
  for (const property of ["x", "y", "dx", "dy"]) listProperty("SVGTextPositioningElement", property, SVGLengthList, lengthKind, property, animatedLengthList);
  listProperty("SVGTextPositioningElement", "rotate", SVGNumberList, numberKind, "rotate", animatedNumberList);
  for (const interfaceName of ["SVGGraphicsElement", "SVGAnimationElement", "SVGMaskElement", "SVGPatternElement"]) {
    put(interfaceName, "requiredExtensions", (element) => listOf(SVGStringList, stringKind(" "), element, "requiredExtensions", false));
    put(interfaceName, "systemLanguage", (element) => listOf(SVGStringList, stringKind(","), element, "systemLanguage", false));
  }

  const enumeration = (interfaceName, property, names, fallback = 1, attribute = property) => put(interfaceName, property, (element) => {
    const get = () => { const i = names.indexOf(element.getAttribute(attribute)); return i > 0 ? i : fallback; };
    const set = (v) => {
      v >>>= 0;
      if (v < 1 || v >= names.length) throw new TypeError("The enumeration value provided is invalid.");
      element.setAttribute(attribute, names[v]);
    };
    return animatedEnumeration({ get, set }, { get });
  });
  const UNITS = ["", "userSpaceOnUse", "objectBoundingBox"];
  enumeration("SVGGradientElement", "gradientUnits", UNITS, 2);
  enumeration("SVGGradientElement", "spreadMethod", ["", "pad", "reflect", "repeat"]);
  enumeration("SVGPatternElement", "patternUnits", UNITS, 2);
  enumeration("SVGPatternElement", "patternContentUnits", UNITS, 1);
  enumeration("SVGMaskElement", "maskUnits", UNITS, 2);
  enumeration("SVGMaskElement", "maskContentUnits", UNITS, 1);
  enumeration("SVGClipPathElement", "clipPathUnits", UNITS, 1);
  enumeration("SVGFilterElement", "filterUnits", UNITS, 2);
  enumeration("SVGFilterElement", "primitiveUnits", UNITS, 1);
  enumeration("SVGMarkerElement", "markerUnits", ["", "userSpaceOnUse", "strokeWidth"], 2);
  const unitConstants = { SVG_UNIT_TYPE_UNKNOWN: 0, SVG_UNIT_TYPE_USERSPACEONUSE: 1, SVG_UNIT_TYPE_OBJECTBOUNDINGBOX: 2 };
  constantsOn(interfaceOf("SVGUnitTypes"), unitConstants);
  if (typeof SVGGradientElement === "function") constantsOn(SVGGradientElement, { SVG_SPREADMETHOD_UNKNOWN: 0, SVG_SPREADMETHOD_PAD: 1, SVG_SPREADMETHOD_REFLECT: 2, SVG_SPREADMETHOD_REPEAT: 3 });
  if (typeof SVGMarkerElement === "function") {
    constantsOn(SVGMarkerElement, { SVG_MARKERUNITS_UNKNOWN: 0, SVG_MARKERUNITS_USERSPACEONUSE: 1, SVG_MARKERUNITS_STROKEWIDTH: 2, SVG_MARKER_ORIENT_UNKNOWN: 0, SVG_MARKER_ORIENT_AUTO: 1, SVG_MARKER_ORIENT_ANGLE: 2 });
    const orient = (element) => element.getAttribute("orient") || "";
    put("SVGMarkerElement", "orientType", (element) => animatedEnumeration({ get: () => (/^auto/.test(orient(element)) ? 1 : 2), set: (v) => element.setAttribute("orient", (v >>> 0) === 1 ? "auto" : "0") }));
    put("SVGMarkerElement", "orientAngle", (element) => animatedAngle(constant(angle(() => parseAngle(orient(element)) || { number: 0, unit: 1 }, (a) => element.setAttribute("orient", a.number + ANGLE_UNITS[a.unit])))));
    define(SVGMarkerElement.prototype, "setOrientToAuto", function setOrientToAuto() { this.setAttribute("orient", "auto"); });
    define(SVGMarkerElement.prototype, "setOrientToAngle", function setOrientToAngle(a) { this.setAttribute("orient", a.valueAsString); });
  }
  const numberProperty = (interfaceName, property, fallback = 0) => put(interfaceName, property, (element) => {
    const get = () => { const text = element.getAttribute(property); const n = numbers(text || ""); return n.length ? (/%\s*$/.test(text) ? n[0] / 100 : n[0]) : fallback; };
    return animatedNumber({ get, set: (v) => element.setAttribute(property, String(finite(v))) }, { get });
  });
  numberProperty("SVGStopElement", "offset");
  numberProperty("SVGGeometryElement", "pathLength");

  // ---- Filter primitives ----
  const reflectString = (interfaceName, property, attribute = property) => put(interfaceName, property, (element) => {
    const get = () => element.getAttribute(attribute) || "";
    return animatedString({ get, set: (v) => element.setAttribute(attribute, String(v)) }, { get });
  });
  const reflectNumber = (interfaceName, property, attribute = property, index = 0, fallback = 0, integer = false) => put(interfaceName, property, (element) => {
    const get = () => { const n = numbers(element.getAttribute(attribute) || ""); const v = n.length ? n[index] ?? n[0] : fallback; return integer ? Math.trunc(v) : v; };
    const set = (v) => {
      const n = numbers(element.getAttribute(attribute) || "");
      const count = index > 0 || n.length > 1 ? 2 : 1;
      const out = count === 2 ? [n[0] ?? fallback, n[1] ?? n[0] ?? fallback] : [n[0] ?? fallback];
      out[Math.min(index, count - 1)] = finite(v);
      element.setAttribute(attribute, out.join(" "));
    };
    return (integer ? animatedInteger : animatedNumber)({ get, set }, { get });
  });
  const outputs = ["Blend", "ColorMatrix", "ComponentTransfer", "Composite", "ConvolveMatrix", "DiffuseLighting", "DisplacementMap", "DropShadow", "Flood", "GaussianBlur", "Image", "Merge", "Morphology", "Offset", "SpecularLighting", "Tile", "Turbulence"];
  const zeroPercent = { x: "0%", y: "0%", width: "100%", height: "100%" };
  for (const name of outputs) {
    const interfaceName = "SVGFE" + name + "Element";
    reflectString(interfaceName, "result");
    for (const property of ["x", "y", "width", "height"]) {
      put(interfaceName, property, (element) => {
        const holder = scratch();
        const read = () => holder.setAttribute("x", element.getAttribute(property) ?? zeroPercent[property]);
        read();
        const length = holder.x;
        new MutationObserver(read).observe(element, { attributes: true, attributeFilter: [property] });
        new MutationObserver(() => { const text = holder.getAttribute("x"); if (text !== (element.getAttribute(property) ?? zeroPercent[property])) element.setAttribute(property, text); }).observe(holder, { attributes: true });
        return length;
      });
    }
  }
  for (const name of ["Blend", "ColorMatrix", "ComponentTransfer", "Composite", "ConvolveMatrix", "DiffuseLighting", "DisplacementMap", "DropShadow", "GaussianBlur", "Morphology", "Offset", "SpecularLighting", "Tile"]) reflectString("SVGFE" + name + "Element", "in1", "in");
  for (const name of ["Blend", "Composite", "DisplacementMap"]) reflectString("SVGFE" + name + "Element", "in2");
  reflectString("SVGFEMergeNodeElement", "in1", "in");
  const modes = ["", "normal", "multiply", "screen", "darken", "lighten", "overlay", "color-dodge", "color-burn", "hard-light", "soft-light", "difference", "exclusion", "hue", "saturation", "color", "luminosity"];
  enumeration("SVGFEBlendElement", "mode", modes);
  enumeration("SVGFECompositeElement", "operator", ["", "over", "in", "out", "atop", "xor", "arithmetic", "lighter"]);
  enumeration("SVGFEColorMatrixElement", "type", ["", "matrix", "saturate", "hueRotate", "luminanceToAlpha"]);
  enumeration("SVGFEMorphologyElement", "operator", ["", "erode", "dilate"]);
  enumeration("SVGFETurbulenceElement", "type", ["", "fractalNoise", "turbulence"], 2);
  enumeration("SVGFETurbulenceElement", "stitchTiles", ["", "stitch", "noStitch"], 2);
  enumeration("SVGFEDisplacementMapElement", "xChannelSelector", ["", "R", "G", "B", "A"], 4);
  enumeration("SVGFEDisplacementMapElement", "yChannelSelector", ["", "R", "G", "B", "A"], 4);
  enumeration("SVGFEConvolveMatrixElement", "edgeMode", ["", "duplicate", "wrap", "none"]);
  enumeration("SVGFEGaussianBlurElement", "edgeMode", ["", "duplicate", "wrap", "none"], 3);
  enumeration("SVGComponentTransferFunctionElement", "type", ["", "identity", "table", "discrete", "linear", "gamma"]);
  for (const property of ["k1", "k2", "k3", "k4"]) reflectNumber("SVGFECompositeElement", property);
  for (const name of ["Offset", "DropShadow"]) for (const property of ["dx", "dy"]) reflectNumber("SVGFE" + name + "Element", property, property, 0, name === "DropShadow" ? 2 : 0);
  for (const name of ["GaussianBlur", "DropShadow"]) {
    reflectNumber("SVGFE" + name + "Element", "stdDeviationX", "stdDeviation", 0, name === "DropShadow" ? 2 : 0);
    reflectNumber("SVGFE" + name + "Element", "stdDeviationY", "stdDeviation", 1, name === "DropShadow" ? 2 : 0);
    define((globalThis["SVGFE" + name + "Element"] || {}).prototype || {}, "setStdDeviation", function setStdDeviation(x, y) { this.setAttribute("stdDeviation", finite(x) + " " + finite(y)); });
  }
  reflectNumber("SVGFEMorphologyElement", "radiusX", "radius", 0);
  reflectNumber("SVGFEMorphologyElement", "radiusY", "radius", 1);
  reflectNumber("SVGFETurbulenceElement", "baseFrequencyX", "baseFrequency", 0);
  reflectNumber("SVGFETurbulenceElement", "baseFrequencyY", "baseFrequency", 1);
  reflectNumber("SVGFETurbulenceElement", "numOctaves", "numOctaves", 0, 1, true);
  reflectNumber("SVGFETurbulenceElement", "seed");
  reflectNumber("SVGFEDisplacementMapElement", "scale");
  reflectNumber("SVGFEDiffuseLightingElement", "surfaceScale", "surfaceScale", 0, 1);
  reflectNumber("SVGFEDiffuseLightingElement", "diffuseConstant", "diffuseConstant", 0, 1);
  reflectNumber("SVGFESpecularLightingElement", "surfaceScale", "surfaceScale", 0, 1);
  reflectNumber("SVGFESpecularLightingElement", "specularConstant", "specularConstant", 0, 1);
  reflectNumber("SVGFESpecularLightingElement", "specularExponent", "specularExponent", 0, 1);
  reflectNumber("SVGFEDistantLightElement", "azimuth");
  reflectNumber("SVGFEDistantLightElement", "elevation");
  for (const property of ["x", "y", "z"]) { reflectNumber("SVGFEPointLightElement", property); reflectNumber("SVGFESpotLightElement", property); }
  for (const property of ["pointsAtX", "pointsAtY", "pointsAtZ", "limitingConeAngle"]) reflectNumber("SVGFESpotLightElement", property);
  reflectNumber("SVGFESpotLightElement", "specularExponent", "specularExponent", 0, 1);
  for (const property of ["slope", "intercept", "amplitude", "exponent", "offset"]) reflectNumber("SVGComponentTransferFunctionElement", property, property, 0, property === "slope" || property === "amplitude" || property === "exponent" ? 1 : 0);
  reflectString("SVGTextPathElement", "href");

  // ---- Boxes and text lengths ----
  // getBBox: the geometry of what is drawn, in the element's own coordinates: a shape's outline, and for a container the boxes of its children under their transforms.
  const boxOfPoints = (points) => {
    if (!points.length) return null;
    let x1 = Infinity, y1 = Infinity, x2 = -Infinity, y2 = -Infinity;
    for (const [x, y] of points) { x1 = Math.min(x1, x); y1 = Math.min(y1, y); x2 = Math.max(x2, x); y2 = Math.max(y2, y); }
    return [x1, y1, x2, y2];
  };
  let textContext;
  const textWidth = (element, text) => {
    textContext = textContext || document.createElement("canvas").getContext("2d");
    const style = getComputedStyle(element);
    if (textContext) textContext.font = style.fontStyle + " " + style.fontWeight + " " + style.fontSize + " " + style.fontFamily;
    return textContext ? textContext.measureText(text).width : text.length * (parseFloat(style.fontSize) || 16) * 0.5;
  };
  const cornersOf = (element) => {
    const local = element.localName;
    if (local === "text" || local === "tspan" || local === "textPath") {
      const text = element.textContent.replace(/\s+/g, " ").trim();
      if (!text) return [];
      const size = parseFloat(getComputedStyle(element).fontSize) || 16, width = textWidth(element, text);
      const first = (name) => { const n = numbers(element.getAttribute(name) || ""); return n.length ? n[0] : 0; };
      const anchor = getComputedStyle(element).getPropertyValue("text-anchor") || element.getAttribute("text-anchor");
      const x = first("x") + first("dx") - (anchor === "middle" ? width / 2 : anchor === "end" ? width : 0), y = first("y") + first("dy");
      return [[x, y - size * 0.8], [x + width, y + size * 0.2]];
    }
    if (local === "rect" || local === "image" || local === "foreignObject") {
      const x = valueOf(element, "x"), y = valueOf(element, "y"), w = valueOf(element, "width"), h = valueOf(element, "height");
      return w > 0 && h > 0 ? [[x, y], [x + w, y + h]] : [];
    }
    if (typeof SVGGeometryElement === "function" && element instanceof SVGGeometryElement) return outline(element).segments.flatMap((s) => [[s[0], s[1]], [s[2], s[3]]]);
    let corners = [];
    if (local === "use") {
      const href = element.getAttribute("href") || element.getAttributeNS("http://www.w3.org/1999/xlink", "href") || "";
      const target = href.startsWith("#") ? element.ownerDocument.getElementById(href.slice(1)) : null;
      if (target && !target.contains(element)) corners = cornersOf(target).map(([x, y]) => [x + valueOf(element, "x"), y + valueOf(element, "y")]);
      return corners;
    }
    for (const child of element.children) {
      if (!(child instanceof SVGElement) || /^(defs|symbol|marker|clipPath|mask|pattern|filter|linearGradient|radialGradient|style|script|title|desc|metadata)$/.test(child.localName)) continue;
      if (child.getAttribute("display") === "none" || getComputedStyle(child).display === "none") continue;
      const box = boxOfPoints(cornersOf(child));
      if (!box) continue;
      let matrix = new DOMMatrix();
      for (const t of parseTransforms(child.getAttribute("transform") || "")) matrix = matrix.multiply(matrixOf(transform(t.type, t.args)));
      for (const [x, y] of [[box[0], box[1]], [box[2], box[1]], [box[0], box[3]], [box[2], box[3]]]) {
        const p = matrix.transformPoint({ x, y });
        corners.push([p.x, p.y]);
      }
    }
    return corners;
  };
  const put2 = (proto, name, value) => Object.defineProperty(proto, name, { value, writable: true, enumerable: true, configurable: true });
  if (typeof SVGGraphicsElement === "function") {
    put2(SVGGraphicsElement.prototype, "getBBox", function getBBox() {
      const box = boxOfPoints(cornersOf(this));
      return box ? new DOMRect(box[0], box[1], box[2] - box[0], box[3] - box[1]) : new DOMRect();
    });
  }
  if (typeof SVGTextContentElement === "function") {
    const characters = (element) => element.textContent.replace(/\s+/g, " ").trim();
    put2(SVGTextContentElement.prototype, "getNumberOfChars", function getNumberOfChars() { return characters(this).length; });
    put2(SVGTextContentElement.prototype, "getComputedTextLength", function getComputedTextLength() { return textWidth(this, characters(this)); });
    put2(SVGTextContentElement.prototype, "getSubStringLength", function getSubStringLength(start, count) {
      const text = characters(this);
      if ((start >>>= 0) >= text.length) throw new DOMException("The character number is out of range.", "IndexSizeError");
      return textWidth(this, text.slice(start, start + (count >>> 0)));
    });
  }

  // ---- SVGSVGElement's own factories ----
  define(SVGSVGElement.prototype, "createSVGNumber", function createSVGNumber() { return freeNumber(); });
  define(SVGSVGElement.prototype, "createSVGAngle", function createSVGAngle() { return freeAngle(); });
  define(SVGSVGElement.prototype, "createSVGLength", function createSVGLength() { const holder = scratch(); holder.setAttribute("x", "0"); return holder.x.baseVal; });
  define(SVGSVGElement.prototype, "createSVGPoint", function createSVGPoint() { return new DOMPoint(); });
  define(SVGSVGElement.prototype, "createSVGMatrix", function createSVGMatrix() { return new DOMMatrix(); });
  define(SVGSVGElement.prototype, "createSVGRect", function createSVGRect() { return new DOMRect(); });
  define(SVGSVGElement.prototype, "createSVGTransform", function createSVGTransform() { return transform(1, [1, 0, 0, 1, 0, 0]); });
  define(SVGSVGElement.prototype, "createSVGTransformFromMatrix", function createSVGTransformFromMatrix(m = {}) { const t = transform(1, [1, 0, 0, 1, 0, 0]); t.setMatrix(m); return t; });

  // ---- Geometry: the outline of a shape as straight pieces, which is what its length and the points along it are read from. ----
  const segmentsOf = (data) => {
    const out = [];  // [x1, y1, x2, y2]
    const tokens = String(data).match(/[MmZzLlHhVvCcSsQqTtAa]|[+-]?(?:\d*\.\d+|\d+\.?)(?:[eE][+-]?\d+)?/g) || [];
    let i = 0, command = "", x = 0, y = 0, startX = 0, startY = 0, cx = 0, cy = 0, last = "";
    const next = () => Number(tokens[i++]);
    // (The flags of an arc may be written with nothing between them.)
    const flag = () => { const t = tokens[i]; if (t === "0" || t === "1") { i++; return Number(t); } tokens[i] = t.slice(1); return Number(t[0]); };
    const line = (nx, ny) => { if (nx !== x || ny !== y) out.push([x, y, nx, ny]); x = nx; y = ny; };
    const curve = (point) => { const sx = x, sy = y; for (let k = 1; k <= 64; k++) { const p = point(k / 64, sx, sy); line(p[0], p[1]); } };
    const cubic = (x1, y1, x2, y2, ex, ey) => curve((t, sx, sy) => { const u = 1 - t; return [u * u * u * sx + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * ex, u * u * u * sy + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * ey]; });
    const quad = (x1, y1, ex, ey) => curve((t, sx, sy) => { const u = 1 - t; return [u * u * sx + 2 * u * t * x1 + t * t * ex, u * u * sy + 2 * u * t * y1 + t * t * ey]; });
    const arc = (rx, ry, rotation, large, sweep, ex, ey) => {
      const sx = x, sy = y;
      if (!rx || !ry) return line(ex, ey);
      rx = Math.abs(rx); ry = Math.abs(ry);
      const phi = rotation * Math.PI / 180, cos = Math.cos(phi), sin = Math.sin(phi);
      const dx = (sx - ex) / 2, dy = (sy - ey) / 2, px = cos * dx + sin * dy, py = -sin * dx + cos * dy;
      const scale = (px * px) / (rx * rx) + (py * py) / (ry * ry);
      if (scale > 1) { rx *= Math.sqrt(scale); ry *= Math.sqrt(scale); }
      const num = Math.max(0, rx * rx * ry * ry - rx * rx * py * py - ry * ry * px * px), den = rx * rx * py * py + ry * ry * px * px;
      const k = (large === sweep ? -1 : 1) * Math.sqrt(den ? num / den : 0);
      const qx = k * rx * py / ry, qy = -k * ry * px / rx;
      const mx = cos * qx - sin * qy + (sx + ex) / 2, my = sin * qx + cos * qy + (sy + ey) / 2;
      const from = Math.atan2((py - qy) / ry, (px - qx) / rx);
      let sweepAngle = Math.atan2((-py - qy) / ry, (-px - qx) / rx) - from;
      if (!sweep && sweepAngle > 0) sweepAngle -= 2 * Math.PI;
      else if (sweep && sweepAngle < 0) sweepAngle += 2 * Math.PI;
      const steps = Math.max(8, Math.ceil(Math.abs(sweepAngle) / (Math.PI / 90)));
      for (let n = 1; n <= steps; n++) {
        const a = from + sweepAngle * n / steps;
        line(n === steps ? ex : mx + rx * Math.cos(a) * cos - ry * Math.sin(a) * sin, n === steps ? ey : my + rx * Math.cos(a) * sin + ry * Math.sin(a) * cos);
      }
    };
    while (i < tokens.length) {
      if (/^[A-Za-z]$/.test(tokens[i])) command = tokens[i++];
      else if (command === "M") command = "L";
      else if (command === "m") command = "l";
      else if (!command || command === "Z" || command === "z") break;
      const relative = command === command.toLowerCase(), ox = relative ? x : 0, oy = relative ? y : 0, kind = command.toUpperCase();
      const need = { M: 2, L: 2, H: 1, V: 1, C: 6, S: 4, Q: 4, T: 2, A: 5, Z: 0 }[kind];
      if (need === undefined || i + need > tokens.length) break;
      if (kind === "Z") { line(startX, startY); }
      else if (kind === "M") { x = next() + ox; y = next() + oy; startX = x; startY = y; }
      else if (kind === "L") { const nx = next() + ox; line(nx, next() + oy); }
      else if (kind === "H") line(next() + ox, y);
      else if (kind === "V") line(x, next() + oy);
      else if (kind === "C") { const x1 = next() + ox, y1 = next() + oy, x2 = next() + ox, y2 = next() + oy, ex = next() + ox, ey = next() + oy; cubic(x1, y1, x2, y2, ex, ey); cx = x2; cy = y2; }
      else if (kind === "S") { const smooth = last === "C" || last === "S", x1 = smooth ? 2 * x - cx : x, y1 = smooth ? 2 * y - cy : y, x2 = next() + ox, y2 = next() + oy, ex = next() + ox, ey = next() + oy; cubic(x1, y1, x2, y2, ex, ey); cx = x2; cy = y2; }
      else if (kind === "Q") { const x1 = next() + ox, y1 = next() + oy, ex = next() + ox, ey = next() + oy; quad(x1, y1, ex, ey); cx = x1; cy = y1; }
      else if (kind === "T") { const smooth = last === "Q" || last === "T", x1 = smooth ? 2 * x - cx : x, y1 = smooth ? 2 * y - cy : y, ex = next() + ox, ey = next() + oy; quad(x1, y1, ex, ey); cx = x1; cy = y1; }
      else { const rx = next(), ry = next(), rotation = next(), large = flag(), sweep = flag(), ex = next() + ox, ey = next() + oy; arc(rx, ry, rotation, large, sweep, ex, ey); }
      last = kind;
    }
    return out;
  };
  const valueOf = (element, name) => (element[name] ? element[name].baseVal.value : 0);
  const outlineData = (element) => {
    const local = element.localName;
    if (local === "path") return element.getAttribute("d") || "";
    if (local === "line") return `M${valueOf(element, "x1")} ${valueOf(element, "y1")}L${valueOf(element, "x2")} ${valueOf(element, "y2")}`;
    if (local === "polyline" || local === "polygon") { const n = numbers(element.getAttribute("points") || ""); return n.length < 4 ? "" : "M" + n.slice(0, n.length & ~1).join(" ") + (local === "polygon" ? "Z" : ""); }
    if (local === "circle" || local === "ellipse") {
      const x = valueOf(element, "cx"), y = valueOf(element, "cy");
      const rx = local === "circle" ? valueOf(element, "r") : valueOf(element, "rx"), ry = local === "circle" ? rx : valueOf(element, "ry");
      return rx && ry ? `M${x + rx} ${y}A${rx} ${ry} 0 0 1 ${x - rx} ${y}A${rx} ${ry} 0 0 1 ${x + rx} ${y}Z` : "";
    }
    if (local === "rect") {
      const x = valueOf(element, "x"), y = valueOf(element, "y"), w = valueOf(element, "width"), h = valueOf(element, "height");
      if (!(w > 0 && h > 0)) return "";
      let rx = element.hasAttribute("rx") ? valueOf(element, "rx") : null, ry = element.hasAttribute("ry") ? valueOf(element, "ry") : null;
      rx = Math.min(rx ?? ry ?? 0, w / 2);
      ry = Math.min(ry ?? rx, h / 2);
      if (!rx || !ry) return `M${x} ${y}H${x + w}V${y + h}H${x}Z`;
      return `M${x + rx} ${y}H${x + w - rx}A${rx} ${ry} 0 0 1 ${x + w} ${y + ry}V${y + h - ry}A${rx} ${ry} 0 0 1 ${x + w - rx} ${y + h}H${x + rx}A${rx} ${ry} 0 0 1 ${x} ${y + h - ry}V${y + ry}A${rx} ${ry} 0 0 1 ${x + rx} ${y}Z`;
    }
    return "";
  };
  const outlines = new WeakMap();  // element -> { data, segments, total }
  const outline = (element) => {
    const data = outlineData(element);
    let held = outlines.get(element);
    if (!held || held.data !== data) {
      const segments = segmentsOf(data);
      held = { data, segments, total: segments.reduce((sum, s) => sum + Math.hypot(s[2] - s[0], s[3] - s[1]), 0) };
      outlines.set(element, held);
    }
    return held;
  };
  if (typeof SVGGeometryElement === "function") {
    define(SVGGeometryElement.prototype, "getTotalLength", function getTotalLength() { return outline(this).total; });
    define(SVGGeometryElement.prototype, "getPointAtLength", function getPointAtLength(distance) {
      const { segments, total } = outline(this);
      if (!segments.length) throw new DOMException("The element has no outline.", "InvalidStateError");
      let left = Math.min(Math.max(finite(distance), 0), total);
      for (const s of segments) {
        const length = Math.hypot(s[2] - s[0], s[3] - s[1]);
        if (left <= length) { const t = length ? left / length : 0; return new DOMPoint(s[0] + (s[2] - s[0]) * t, s[1] + (s[3] - s[1]) * t); }
        left -= length;
      }
      const end = segments[segments.length - 1];
      return new DOMPoint(end[2], end[3]);
    });
    // (Nonzero winding for the fill; within half the stroke's width of the outline for the stroke.)
    define(SVGGeometryElement.prototype, "isPointInFill", function isPointInFill(point = {}) {
      const px = point.x || 0, py = point.y || 0;
      const rule = getComputedStyle(this).getPropertyValue("fill-rule") || this.getAttribute("fill-rule");
      let winding = 0, crossings = 0;
      const open = [];
      let first = null, end = null;
      for (const s of outline(this).segments) {
        if (!end || s[0] !== end[0] || s[1] !== end[1]) { if (first && end) open.push([end[0], end[1], first[0], first[1]]); first = [s[0], s[1]]; }
        end = [s[2], s[3]];
      }
      if (first && end) open.push([end[0], end[1], first[0], first[1]]);
      for (const [x1, y1, x2, y2] of outline(this).segments.concat(open)) {
        if ((y1 <= py) === (y2 <= py)) continue;
        if (x1 + (py - y1) / (y2 - y1) * (x2 - x1) > px) { winding += y2 > y1 ? 1 : -1; crossings++; }
      }
      return rule === "evenodd" ? crossings % 2 === 1 : winding !== 0;
    });
    define(SVGGeometryElement.prototype, "isPointInStroke", function isPointInStroke(point = {}) {
      const px = point.x || 0, py = point.y || 0;
      const half = (parseFloat(getComputedStyle(this).getPropertyValue("stroke-width") || this.getAttribute("stroke-width") || "1") || 1) / 2;
      return outline(this).segments.some(([x1, y1, x2, y2]) => {
        const dx = x2 - x1, dy = y2 - y1, t = Math.max(0, Math.min(1, ((px - x1) * dx + (py - y1) * dy) / (dx * dx + dy * dy || 1)));
        return Math.hypot(px - x1 - t * dx, py - y1 - t * dy) <= half;
      });
    });
  }

  // ---- More of the elements: the root element's own members, text positions and the attributes that reflect ----
  {
    const start = performance.now();
    let offset = 0, scale = 1, paused = false, pausedAt = 0, suspended = 0;
    const translate = new WeakMap();
    getter(SVGSVGElement.prototype, "currentScale", function () { return scale; }, function (v) { scale = finite(v); });
    getter(SVGSVGElement.prototype, "currentTranslate", function () { let p = translate.get(this); if (!p) translate.set(this, (p = new DOMPoint())); return p; });
    getter(SVGSVGElement.prototype, "zoomAndPan", function () { return this.getAttribute("zoomAndPan") === "disable" ? 1 : 2; }, function (v) { this.setAttribute("zoomAndPan", (v >>> 0) === 1 ? "disable" : "magnify"); });
    const clock = () => (paused ? pausedAt : (performance.now() - start) / 1000) + offset;
    put2(SVGSVGElement.prototype, "pauseAnimations", function pauseAnimations() { if (!paused) { pausedAt = (performance.now() - start) / 1000; paused = true; } });
    put2(SVGSVGElement.prototype, "unpauseAnimations", function unpauseAnimations() { if (paused) { offset -= (performance.now() - start) / 1000 - pausedAt; paused = false; } });
    put2(SVGSVGElement.prototype, "animationsPaused", function animationsPaused() { return paused; });
    put2(SVGSVGElement.prototype, "getCurrentTime", function getCurrentTime() { return clock(); });
    put2(SVGSVGElement.prototype, "setCurrentTime", function setCurrentTime(seconds) { offset += finite(seconds) - clock(); });
    put2(SVGSVGElement.prototype, "deselectAll", function deselectAll() { getSelection().removeAllRanges(); });
    put2(SVGSVGElement.prototype, "forceRedraw", function forceRedraw() {});
    put2(SVGSVGElement.prototype, "suspendRedraw", function suspendRedraw() { return ++suspended; });
    put2(SVGSVGElement.prototype, "unsuspendRedraw", function unsuspendRedraw(handle) { if (handle >>> 0 > suspended) throw new DOMException("The handle is not valid.", "NotFoundError"); });
    put2(SVGSVGElement.prototype, "unsuspendRedrawAll", function unsuspendRedrawAll() {});
    put2(SVGSVGElement.prototype, "getElementById", function getElementById(id) { return this.querySelector("[id=" + JSON.stringify(String(id)) + "]"); });
    const boxOf = (element) => { const b = element.getBBox(); return [b.x, b.y, b.x + b.width, b.y + b.height]; };
    const rectOf2 = (r) => [r.x, r.y, r.x + r.width, r.y + r.height];
    const intersects = (a, b) => a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3];
    const encloses = (outer, inner) => outer[0] <= inner[0] && outer[1] <= inner[1] && outer[2] >= inner[2] && outer[3] >= inner[3];
    const listOf2 = (svg, rect, test) => {
      const found = [...svg.querySelectorAll("*")].filter((e) => e instanceof SVGGraphicsElement && !(e instanceof SVGSVGElement) && !e.children.length && test(rectOf2(rect), boxOf(e)));
      return found;
    };
    put2(SVGSVGElement.prototype, "checkIntersection", function checkIntersection(element, rect) { return intersects(rectOf2(rect), boxOf(element)); });
    put2(SVGSVGElement.prototype, "checkEnclosure", function checkEnclosure(element, rect) { return encloses(rectOf2(rect), boxOf(element)); });
    put2(SVGSVGElement.prototype, "getIntersectionList", function getIntersectionList(rect) { return listOf2(this, rect, intersects); });
    put2(SVGSVGElement.prototype, "getEnclosureList", function getEnclosureList(rect) { return listOf2(this, rect, encloses); });
  }
  if (typeof SVGTextContentElement === "function") {
    const text = (element) => element.textContent.replace(/\s+/g, " ").trim();
    const anchorX = (element) => { const n = numbers(element.getAttribute("x") || ""); return (n.length ? n[0] : 0) + (numbers(element.getAttribute("dx") || "")[0] || 0); };
    const baseY = (element) => (numbers(element.getAttribute("y") || "")[0] || 0) + (numbers(element.getAttribute("dy") || "")[0] || 0);
    const advance = (element, upTo) => (upTo ? element.getSubStringLength(0, upTo) : 0);
    const out = (element, index) => { if ((index >>>= 0) >= text(element).length) throw new DOMException("The character index is out of range.", "IndexSizeError"); return index; };
    put2(SVGTextContentElement.prototype, "getStartPositionOfChar", function getStartPositionOfChar(index) { index = out(this, index); return new DOMPoint(anchorX(this) + advance(this, index), baseY(this)); });
    put2(SVGTextContentElement.prototype, "getEndPositionOfChar", function getEndPositionOfChar(index) { index = out(this, index); return new DOMPoint(anchorX(this) + advance(this, index + 1), baseY(this)); });
    put2(SVGTextContentElement.prototype, "getExtentOfChar", function getExtentOfChar(index) {
      index = out(this, index);
      const size = parseFloat(getComputedStyle(this).fontSize) || 16;
      return new DOMRect(anchorX(this) + advance(this, index), baseY(this) - size * 0.8, this.getSubStringLength(index, 1), size);
    });
    put2(SVGTextContentElement.prototype, "getRotationOfChar", function getRotationOfChar(index) { out(this, index); const r = numbers(this.getAttribute("rotate") || ""); return r.length ? r[Math.min(index >>> 0, r.length - 1)] : 0; });
    put2(SVGTextContentElement.prototype, "getCharNumAtPosition", function getCharNumAtPosition(point = {}) {
      const total = text(this).length;
      for (let i = 0; i < total; i++) {
        const box = this.getExtentOfChar(i);
        if (point.x >= box.x && point.x < box.x + box.width && point.y >= box.y && point.y <= box.y + box.height) return i;
      }
      return -1;
    });
    put2(SVGTextContentElement.prototype, "selectSubString", function selectSubString(start, count) {
      const total = text(this).length;
      if ((start >>>= 0) >= total) throw new DOMException("The character index is out of range.", "IndexSizeError");
      const node = this.firstChild;
      if (!node || node.nodeType !== Node.TEXT_NODE) return;
      const range = document.createRange();
      range.setStart(node, Math.min(start, node.data.length));
      range.setEnd(node, Math.min(start + (count >>> 0), node.data.length));
      getSelection().removeAllRanges();
      getSelection().addRange(range);
    });
    enumeration("SVGTextContentElement", "lengthAdjust", ["", "spacing", "spacingAndGlyphs"], 1);
  }
  const reflectText = (interfaceName, property, attribute = property.toLowerCase()) => {
    const C = globalThis[interfaceName];
    if (typeof C === "function") getter(C.prototype, property, function () { return this.getAttribute(attribute) || ""; }, function (v) { this.setAttribute(attribute, String(v)); });
  };
  for (const [property, attribute] of [["download", "download"], ["hreflang", "hreflang"], ["ping", "ping"], ["referrerPolicy", "referrerpolicy"], ["rel", "rel"], ["type", "type"]]) reflectText("SVGAElement", property, attribute);
  if (typeof SVGAElement === "function") {
    getter(SVGAElement.prototype, "interestForElement", function () { return null; }, function () {});
  }
  for (const [property, attribute] of [["media", "media"], ["title", "title"], ["type", "type"]]) reflectText("SVGStyleElement", property, attribute);
  if (typeof SVGStyleElement === "function") {
    getter(SVGStyleElement.prototype, "disabled", function () { return !!(this.sheet && this.sheet.disabled); }, function (v) { if (this.sheet) this.sheet.disabled = !!v; });
    getter(SVGStyleElement.prototype, "sheet", function () { return [...document.styleSheets].find((s) => s.ownerNode === this) || null; });
  }
  reflectText("SVGScriptElement", "type");
  if (typeof SVGScriptElement === "function") getter(SVGScriptElement.prototype, "async", function () { return this.hasAttribute("async"); }, function (v) { this.toggleAttribute("async", !!v); });
  reflectText("SVGImageElement", "crossOrigin", "crossorigin");
  reflectText("SVGImageElement", "decoding");
  if (typeof SVGImageElement === "function") {
    put2(SVGImageElement.prototype, "decode", function decode() {
      const href = this.href.baseVal;
      if (!href) return Promise.reject(new DOMException("The source image cannot be decoded.", "EncodingError"));
      return new Promise((resolve, reject) => { const image = new Image(); image.onload = () => resolve(); image.onerror = () => reject(new DOMException("The source image cannot be decoded.", "EncodingError")); image.src = new URL(href, this.baseURI).href; });
    });
  }
})();
