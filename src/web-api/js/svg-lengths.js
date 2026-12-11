// The lengths of SVG elements as script reads them (https://svgwg.org/svg2-draft/types.html#InterfaceSVGLength, #InterfaceSVGAnimatedLength): rect.width.baseVal.value, circle.r, svg.height and the like. Each is an
// SVGAnimatedLength over the attribute, read when it is asked for: the attribute is the one place the value is kept.
(() => {
  "use strict";
  if (typeof SVGElement !== "function" || typeof SVGSVGElement !== "function" || typeof document === "undefined") return;
  const define = (target, name, value) => Object.defineProperty(target, name, { value, writable: true, enumerable: false, configurable: true });
  const token = {};
  const illegal = () => { throw new TypeError("Illegal constructor"); };

  const NUMBER = 1, PERCENTAGE = 2, EMS = 3, EXS = 4, PX = 5, CM = 6, MM = 7, IN = 8, PT = 9, PC = 10;
  const SUFFIX = ["", "", "%", "em", "ex", "px", "cm", "mm", "in", "pt", "pc"];
  const PER_UNIT = { [CM]: 96 / 2.54, [MM]: 96 / 25.4, [IN]: 96, [PT]: 96 / 72, [PC]: 16, [PX]: 1, [NUMBER]: 1 };
  const NUMBER_PATTERN = /^\s*([+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?)\s*(%|em|ex|px|cm|mm|in|pt|pc)?\s*$/;
  const parse = (text) => {
    const m = NUMBER_PATTERN.exec(String(text));
    return m ? { number: parseFloat(m[1]), unit: m[2] ? SUFFIX.indexOf(m[2]) : NUMBER } : null;
  };
  const note = (number, unit) => String(number) + SUFFIX[unit];
  const notAllowed = (what) => new DOMException(what, "NoModificationAllowedError");

  // The length a percentage is of: the viewport of the nearest svg element, by the direction the attribute runs in.
  const horizontal = new Set(["x", "cx", "rx", "width", "x1", "x2"]);
  const vertical = new Set(["y", "cy", "ry", "height", "y1", "y2"]);
  const viewportOf = (element, name) => {
    let svg = element.nearestViewportElement || element;
    while (svg && !(svg instanceof SVGSVGElement)) svg = svg.parentNode;
    let w = 300, h = 150;
    if (svg) {
      const box = svg.getAttribute("viewBox");
      const parts = box ? box.trim().split(/[\s,]+/).map(Number) : [];
      if (parts.length === 4 && parts.every(Number.isFinite)) { w = parts[2]; h = parts[3]; }
      else {
        const aw = parse(svg.getAttribute("width") || ""), ah = parse(svg.getAttribute("height") || "");
        if (aw && aw.unit !== PERCENTAGE) w = aw.number * (PER_UNIT[aw.unit] || 1);
        if (ah && ah.unit !== PERCENTAGE) h = ah.number * (PER_UNIT[ah.unit] || 1);
      }
    }
    return horizontal.has(name) ? w : vertical.has(name) ? h : Math.sqrt((w * w + h * h) / 2);
  };
  const fontSizeOf = (element) => {
    try { return parseFloat(getComputedStyle(element).fontSize) || 16; } catch (e) { return 16; }
  };
  const toUserUnits = (element, name, number, unit) => {
    if (unit === PERCENTAGE) return (number / 100) * viewportOf(element, name);
    if (unit === EMS) return number * fontSizeOf(element);
    if (unit === EXS) return number * fontSizeOf(element) / 2;
    return number * (PER_UNIT[unit] || 1);
  };
  const fromUserUnits = (element, name, value, unit) => {
    if (unit === PERCENTAGE) return (value / viewportOf(element, name)) * 100;
    if (unit === EMS) return value / fontSizeOf(element);
    if (unit === EXS) return value / (fontSizeOf(element) / 2);
    return value / (PER_UNIT[unit] || 1);
  };

  const state = new WeakMap();  // SVGLength -> { element, name, fallback, readOnly }
  const read = (length) => {
    const s = state.get(length);
    if (!s) throw new TypeError("Illegal invocation");
    const text = s.element.getAttribute(s.name);
    return (text === null ? null : parse(text)) || s.fallback;
  };
  const write = (length, number, unit) => {
    const s = state.get(length);
    if (s.readOnly) throw notAllowed("The attribute is read-only.");
    s.element.setAttribute(s.name, note(number, unit));
  };

  class SVGLength {
    constructor(t) { if (t !== token) illegal(); }
    get unitType() { return read(this).unit; }
    get value() { const s = state.get(this), l = read(this); return toUserUnits(s.element, s.name, l.number, l.unit); }
    set value(v) {
      const s = state.get(this);
      v = Number(v);
      if (!Number.isFinite(v)) throw new TypeError("Failed to set the 'value' property on 'SVGLength': The provided float value is non-finite.");
      const l = read(this);
      write(this, fromUserUnits(s.element, s.name, v, l.unit), l.unit);
    }
    get valueInSpecifiedUnits() { return read(this).number; }
    set valueInSpecifiedUnits(v) {
      v = Number(v);
      if (!Number.isFinite(v)) throw new TypeError("Failed to set the 'valueInSpecifiedUnits' property on 'SVGLength': The provided float value is non-finite.");
      write(this, v, read(this).unit);
    }
    get valueAsString() { const l = read(this); return note(l.number, l.unit); }
    set valueAsString(text) {
      const l = parse(text);
      if (!l) throw new DOMException("Failed to set the 'valueAsString' property on 'SVGLength': The value provided ('" + text + "') is invalid.", "SyntaxError");
      write(this, l.number, l.unit);
    }
    newValueSpecifiedUnits(unitType, value) {
      unitType = unitType >>> 0;
      if (unitType < NUMBER || unitType > PC) throw new DOMException("Failed to execute 'newValueSpecifiedUnits' on 'SVGLength': Invalid unit type.", "NotSupportedError");
      value = Number(value);
      if (!Number.isFinite(value)) throw new TypeError("Failed to execute 'newValueSpecifiedUnits' on 'SVGLength': The provided float value is non-finite.");
      write(this, value, unitType);
    }
    convertToSpecifiedUnits(unitType) {
      unitType = unitType >>> 0;
      if (unitType < NUMBER || unitType > PC) throw new DOMException("Failed to execute 'convertToSpecifiedUnits' on 'SVGLength': Invalid unit type.", "NotSupportedError");
      const s = state.get(this), l = read(this);
      write(this, fromUserUnits(s.element, s.name, toUserUnits(s.element, s.name, l.number, l.unit), unitType), unitType);
    }
  }
  const constants = { SVG_LENGTHTYPE_UNKNOWN: 0, SVG_LENGTHTYPE_NUMBER: NUMBER, SVG_LENGTHTYPE_PERCENTAGE: PERCENTAGE, SVG_LENGTHTYPE_EMS: EMS, SVG_LENGTHTYPE_EXS: EXS, SVG_LENGTHTYPE_PX: PX, SVG_LENGTHTYPE_CM: CM, SVG_LENGTHTYPE_MM: MM, SVG_LENGTHTYPE_IN: IN, SVG_LENGTHTYPE_PT: PT, SVG_LENGTHTYPE_PC: PC };
  for (const [name, value] of Object.entries(constants)) {
    Object.defineProperty(SVGLength, name, { value, enumerable: true });
    Object.defineProperty(SVGLength.prototype, name, { value, enumerable: true });
  }
  for (const name of ["unitType", "value", "valueInSpecifiedUnits", "valueAsString", "newValueSpecifiedUnits", "convertToSpecifiedUnits"]) {
    const d = Object.getOwnPropertyDescriptor(SVGLength.prototype, name);
    Object.defineProperty(SVGLength.prototype, name, { ...d, enumerable: true });
  }
  Object.defineProperty(SVGLength.prototype, Symbol.toStringTag, { value: "SVGLength", configurable: true });
  define(globalThis, "SVGLength", SVGLength);

  const animated = new WeakMap();  // SVGAnimatedLength -> { base, anim }
  class SVGAnimatedLength {
    constructor(t) { if (t !== token) illegal(); }
    get baseVal() { return animated.get(this).base; }
    get animVal() { return animated.get(this).anim; }
  }
  for (const name of ["baseVal", "animVal"]) {
    const d = Object.getOwnPropertyDescriptor(SVGAnimatedLength.prototype, name);
    Object.defineProperty(SVGAnimatedLength.prototype, name, { ...d, enumerable: true });
  }
  Object.defineProperty(SVGAnimatedLength.prototype, Symbol.toStringTag, { value: "SVGAnimatedLength", configurable: true });
  define(globalThis, "SVGAnimatedLength", SVGAnimatedLength);

  const made = new WeakMap();  // element -> Map(name -> SVGAnimatedLength)
  const lengthOf = (element, name, fallback) => {
    let byName = made.get(element);
    if (!byName) { byName = new Map(); made.set(element, byName); }
    let a = byName.get(name);
    if (!a) {
      const make = (readOnly) => { const l = new SVGLength(token); state.set(l, { element, name, fallback, readOnly }); return l; };
      a = new SVGAnimatedLength(token);
      animated.set(a, { base: make(false), anim: make(true) });
      byName.set(name, a);
    }
    return a;
  };

  const zero = { number: 0, unit: NUMBER }, full = { number: 100, unit: PERCENTAGE };
  const table = {
    SVGSVGElement: { x: zero, y: zero, width: full, height: full },
    SVGRectElement: { x: zero, y: zero, width: zero, height: zero, rx: zero, ry: zero },
    SVGCircleElement: { cx: zero, cy: zero, r: zero },
    SVGEllipseElement: { cx: zero, cy: zero, rx: zero, ry: zero },
    SVGLineElement: { x1: zero, y1: zero, x2: zero, y2: zero },
    SVGImageElement: { x: zero, y: zero, width: zero, height: zero },
    SVGForeignObjectElement: { x: zero, y: zero, width: zero, height: zero },
    SVGUseElement: { x: zero, y: zero, width: zero, height: zero },
    SVGMaskElement: { x: { number: -10, unit: PERCENTAGE }, y: { number: -10, unit: PERCENTAGE }, width: { number: 120, unit: PERCENTAGE }, height: { number: 120, unit: PERCENTAGE } },
    SVGPatternElement: { x: zero, y: zero, width: zero, height: zero },
    SVGLinearGradientElement: { x1: zero, y1: zero, x2: full, y2: zero },
    SVGRadialGradientElement: { cx: { number: 50, unit: PERCENTAGE }, cy: { number: 50, unit: PERCENTAGE }, r: { number: 50, unit: PERCENTAGE }, fx: { number: 50, unit: PERCENTAGE }, fy: { number: 50, unit: PERCENTAGE }, fr: zero },
    SVGMarkerElement: { refX: zero, refY: zero, markerWidth: { number: 3, unit: NUMBER }, markerHeight: { number: 3, unit: NUMBER } },
    SVGTextContentElement: { textLength: zero },
    SVGFilterElement: { x: { number: -10, unit: PERCENTAGE }, y: { number: -10, unit: PERCENTAGE }, width: { number: 120, unit: PERCENTAGE }, height: { number: 120, unit: PERCENTAGE } },
  };
  for (const [interfaceName, names] of Object.entries(table)) {
    const C = globalThis[interfaceName];
    if (typeof C !== "function") continue;
    for (const [name, fallback] of Object.entries(names)) {
      if (Object.prototype.hasOwnProperty.call(C.prototype, name)) continue;
      Object.defineProperty(C.prototype, name, { get: Object.getOwnPropertyDescriptor({ get [name]() { return lengthOf(this, name, fallback); } }, name).get, set: undefined, enumerable: true, configurable: true });
    }
  }
})();
