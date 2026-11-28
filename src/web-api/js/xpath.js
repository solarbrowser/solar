// XPath 1.0 (https://www.w3.org/TR/xpath-10/) as the DOM gives it (https://dom.spec.whatwg.org/#xpath): document.evaluate, createExpression, XPathEvaluator and XPathResult. An
// expression is parsed into functions of a context, once. Node sets are arrays, put into document order where the order can be seen.
(() => {
  "use strict";
  if (typeof document === "undefined" || typeof Document !== "function" || typeof globalThis.XPathResult === "function") return;

  const HTML = "http://www.w3.org/1999/xhtml", XMLNS = "http://www.w3.org/2000/xmlns/", XML = "http://www.w3.org/XML/1998/namespace";
  const syntax = (why) => new DOMException("The expression is not a legal XPath: " + why, "SyntaxError");

  // ---- Nodes ----
  const parentOf = (node) => (node.nodeType === 2 ? node.ownerElement : node.parentNode);
  const textOf = (node) => {
    let out = "";
    for (let child = node.firstChild; child; child = child.nextSibling) {
      if (child.nodeType === 3 || child.nodeType === 4) out += child.data;
      else if (child.nodeType === 1) out += textOf(child);
    }
    return out;
  };
  const stringOf = (node) => (node.nodeType === 1 || node.nodeType === 9 || node.nodeType === 11 ? textOf(node) : node.nodeValue || "");
  const order = (a, b) => (a === b ? 0 : a.compareDocumentPosition(b) & 4 ? -1 : 1);
  const sorted = (nodes) => (nodes.length < 2 ? nodes : Array.from(new Set(nodes)).sort(order));
  const visible = (node) => node && node.nodeType !== 10;

  // ---- Values ----
  const toText = (v) => {
    if (Array.isArray(v)) return v.length ? stringOf(sorted(v)[0]) : "";
    if (typeof v === "number") {
      if (!Number.isFinite(v) || Number.isInteger(v)) return Number.isInteger(v) && Math.abs(v) >= 1e21 ? BigInt(v).toString() : String(v === 0 ? 0 : v);
      const s = String(v);
      return s.includes("e") ? v.toFixed(20).replace(/\.?0+$/, "") : s;
    }
    return String(v);
  };
  const parseNumber = (s) => (/^[ \t\r\n]*-?(\d+(\.\d*)?|\.\d+)[ \t\r\n]*$/.test(s) ? Number(s) : NaN);
  const toNumber = (v) => (typeof v === "number" ? v : typeof v === "boolean" ? Number(v) : parseNumber(toText(v)));
  const toBoolean = (v) => (Array.isArray(v) ? v.length > 0 : typeof v === "number" ? v !== 0 && !Number.isNaN(v) : typeof v === "string" ? v !== "" : v);
  const nodeSet = (v) => {
    if (!Array.isArray(v)) throw new TypeError("The expression does not give a node set.");
    return v;
  };

  function compare(op, a, b) {
    const test = { "=": (x, y) => x === y, "!=": (x, y) => x !== y, "<": (x, y) => x < y, "<=": (x, y) => x <= y, ">": (x, y) => x > y, ">=": (x, y) => x >= y }[op];
    const equality = op === "=" || op === "!=";
    if (Array.isArray(a) && Array.isArray(b)) {
      const right = b.map(stringOf);
      return a.some((node) => { const left = stringOf(node); return right.some((r) => (equality ? test(left, r) : test(parseNumber(left), parseNumber(r)))); });
    }
    if (Array.isArray(a) || Array.isArray(b)) {
      const set = Array.isArray(a) ? a : b, other = Array.isArray(a) ? b : a;
      const ordered = (x, y) => (Array.isArray(a) ? test(x, y) : test(y, x));
      if (typeof other === "boolean") return equality ? ordered(set.length > 0, other) : ordered(Number(set.length > 0), Number(other));
      return set.some((node) => {
        const s = stringOf(node);
        if (typeof other === "number" || !equality) return ordered(parseNumber(s), toNumber(other));
        return ordered(s, other);
      });
    }
    if (!equality) return test(toNumber(a), toNumber(b));
    if (typeof a === "boolean" || typeof b === "boolean") return test(toBoolean(a), toBoolean(b));
    if (typeof a === "number" || typeof b === "number") return test(toNumber(a), toNumber(b));
    return test(toText(a), toText(b));
  }

  // ---- Tokens ----
  const NAME = "[\\p{L}_][\\p{L}\\p{N}\\p{M}_.\\-\\u00B7]*";
  const TOKEN = new RegExp(
    "[ \\t\\r\\n]*(?:(\\d+(?:\\.\\d*)?|\\.\\d+)|(\"[^\"]*\"|'[^']*')|(\\$(?:" + NAME + ":)?" + NAME + ")|(//|::|\\.\\.|!=|<=|>=|[()\\[\\].@,/|+\\-=<>*])|((?:" + NAME + ")(?::(?:" + NAME + "|\\*))?))", "uy");

  function tokenize(text) {
    const tokens = [];
    TOKEN.lastIndex = 0;
    const end = text.replace(/[ \t\r\n]+$/, "").length;
    while (TOKEN.lastIndex < end) {
      const m = TOKEN.exec(text);
      if (!m) throw syntax(text);
      const before = tokens[tokens.length - 1];
      // (After what can end an operand, * and a name are operators.)
      const operator = !!before && !(before.type === "op" || ["@", "::", "(", "[", ",", "/", "//", "|", "+", "-", "=", "!=", "<", "<=", ">", ">="].includes(before.value) && before.type === "punct");
      if (m[1] !== undefined) tokens.push({ type: "number", value: Number(m[1]) });
      else if (m[2] !== undefined) tokens.push({ type: "string", value: m[2].slice(1, -1) });
      else if (m[3] !== undefined) tokens.push({ type: "variable", value: m[3].slice(1) });
      else if (m[4] !== undefined) tokens.push(m[4] === "*" ? (operator ? { type: "op", value: "*" } : { type: "name", value: "*" }) : { type: "punct", value: m[4] });
      else if (operator && (m[5] === "and" || m[5] === "or" || m[5] === "div" || m[5] === "mod")) tokens.push({ type: "op", value: m[5] });
      else tokens.push({ type: "name", value: m[5] });
    }
    return tokens;
  }

  // ---- Axes: the nodes along each from a node, nearest first ----
  const descendants = (node, out) => {
    for (let child = node.firstChild; child; child = child.nextSibling) {
      if (!visible(child)) continue;
      out.push(child);
      descendants(child, out);
    }
    return out;
  };
  const along = (node, step) => {
    const out = [];
    for (let at = step(node); at; at = step(at)) if (visible(at)) out.push(at);
    return out;
  };
  const AXES = {
    child: (n) => { const out = []; if (n.nodeType !== 2) for (let c = n.firstChild; c; c = c.nextSibling) if (visible(c)) out.push(c); return out; },
    descendant: (n) => (n.nodeType === 2 ? [] : descendants(n, [])),
    "descendant-or-self": (n) => (n.nodeType === 2 ? [n] : descendants(n, [n])),
    parent: (n) => (parentOf(n) ? [parentOf(n)] : []),
    ancestor: (n) => along(n, parentOf),
    "ancestor-or-self": (n) => [n, ...along(n, parentOf)],
    self: (n) => [n],
    "following-sibling": (n) => (n.nodeType === 2 ? [] : along(n, (x) => x.nextSibling)),
    "preceding-sibling": (n) => (n.nodeType === 2 ? [] : along(n, (x) => x.previousSibling)),
    following: (n) => {
      const out = [];
      let at = n;
      if (n.nodeType === 2) { at = n.ownerElement; if (at) descendants(at, out); }
      for (; at; at = parentOf(at)) for (let s = at.nextSibling; s; s = s.nextSibling) if (visible(s)) { out.push(s); descendants(s, out); }
      return out;
    },
    preceding: (n) => {
      const out = [];
      for (let at = n.nodeType === 2 ? n.ownerElement : n; at; at = parentOf(at)) {
        for (let s = at.previousSibling; s; s = s.previousSibling) if (visible(s)) out.push(...descendants(s, [s]).reverse());
      }
      return out;
    },
    attribute: (n) => (n.nodeType === 1 ? Array.from(n.attributes).filter((a) => a.namespaceURI !== XMLNS) : []),
    namespace: () => [],
  };

  function nodeTest(axis, name, resolve) {
    const principal = axis === "attribute" ? 2 : 1;
    if (name === "*") return (n) => n.nodeType === principal;
    const colon = name.indexOf(":");
    if (colon >= 0) {
      const namespace = resolve(name.slice(0, colon)), local = name.slice(colon + 1);
      return (n) => n.nodeType === principal && n.namespaceURI === namespace && (local === "*" || n.localName === local);
    }
    const lower = name.replace(/[A-Z]/g, (c) => c.toLowerCase());
    return (n) => {
      if (n.nodeType !== principal) return false;
      // (In an HTML document a plain name finds HTML elements and their attributes whatever case it is written in.)
      if (principal === 1) {
        if (n.ownerDocument.contentType === "text/html") return n.namespaceURI === HTML ? n.localName === lower : n.namespaceURI === null && n.localName === name;
        return n.namespaceURI === null && n.localName === name;
      }
      const owner = n.ownerElement;
      if (n.namespaceURI !== null) return false;
      return n.localName === (owner && owner.namespaceURI === HTML && owner.ownerDocument.contentType === "text/html" ? lower : name);
    };
  }

  // ---- Functions ----
  const first = (context, args) => (args.length ? sorted(nodeSet(args[0]))[0] : context.node);
  const given = (context, args) => (args.length ? toText(args[0]) : stringOf(context.node));
  const qualified = (node) => (node && (node.nodeType === 1 || node.nodeType === 2) ? (node.prefix ? node.prefix + ":" : "") + node.localName : node && node.nodeType === 7 ? node.target : "");
  const round = (n) => (Number.isFinite(n) ? (n < 0 && n >= -0.5 ? -0 : Math.floor(n + 0.5)) : n);
  const FUNCTIONS = {
    last: [0, 0, (c) => c.size],
    position: [0, 0, (c) => c.position],
    count: [1, 1, (c, [set]) => nodeSet(set).length],
    id: [1, 1, (c, [value]) => {
      const words = (Array.isArray(value) ? value.map(stringOf).join(" ") : toText(value)).split(/[ \t\r\n]+/).filter(Boolean);
      const owner = c.node.nodeType === 9 ? c.node : c.node.ownerDocument;
      return sorted(words.map((id) => owner.getElementById(id)).filter(Boolean));
    }],
    "local-name": [0, 1, (c, args) => { const n = first(c, args); return n && (n.nodeType === 1 || n.nodeType === 2) ? n.localName : n && n.nodeType === 7 ? n.target : ""; }],
    "namespace-uri": [0, 1, (c, args) => { const n = first(c, args); return (n && (n.nodeType === 1 || n.nodeType === 2) && n.namespaceURI) || ""; }],
    name: [0, 1, (c, args) => qualified(first(c, args))],
    string: [0, 1, (c, args) => given(c, args)],
    concat: [2, Infinity, (c, args) => args.map(toText).join("")],
    "starts-with": [2, 2, (c, [a, b]) => toText(a).startsWith(toText(b))],
    contains: [2, 2, (c, [a, b]) => toText(a).includes(toText(b))],
    "substring-before": [2, 2, (c, [a, b]) => { const s = toText(a), at = s.indexOf(toText(b)); return at < 0 ? "" : s.slice(0, at); }],
    "substring-after": [2, 2, (c, [a, b]) => { const s = toText(a), t = toText(b), at = s.indexOf(t); return at < 0 ? "" : s.slice(at + t.length); }],
    substring: [2, 3, (c, [a, b, d]) => {
      const chars = Array.from(toText(a)), from = round(toNumber(b)), to = d === undefined ? Infinity : from + round(toNumber(d));
      return chars.filter((_, i) => i + 1 >= from && i + 1 < to).join("");
    }],
    "string-length": [0, 1, (c, args) => Array.from(given(c, args)).length],
    "normalize-space": [0, 1, (c, args) => given(c, args).replace(/[ \t\r\n]+/g, " ").replace(/^ | $/g, "")],
    translate: [3, 3, (c, [a, b, d]) => {
      const from = Array.from(toText(b)), to = Array.from(toText(d));
      return Array.from(toText(a)).map((ch) => { const at = from.indexOf(ch); return at < 0 ? ch : to[at] || ""; }).join("");
    }],
    boolean: [1, 1, (c, [v]) => toBoolean(v)],
    not: [1, 1, (c, [v]) => !toBoolean(v)],
    true: [0, 0, () => true],
    false: [0, 0, () => false],
    lang: [1, 1, (c, [v]) => {
      const fold = (t) => t.replace(/[A-Z]/g, (c) => c.toLowerCase());  // (ASCII only)
      const wanted = fold(toText(v));
      for (let n = c.node; n; n = parentOf(n)) {
        if (n.nodeType !== 1) continue;
        const lang = n.getAttributeNS(XML, "lang") ?? n.getAttribute("xml:lang");
        if (lang !== null) { const has = fold(lang); return has === wanted || has.startsWith(wanted + "-"); }
      }
      return false;
    }],
    number: [0, 1, (c, args) => (args.length ? toNumber(args[0]) : parseNumber(stringOf(c.node)))],
    sum: [1, 1, (c, [set]) => nodeSet(set).reduce((total, n) => total + parseNumber(stringOf(n)), 0)],
    floor: [1, 1, (c, [v]) => Math.floor(toNumber(v))],
    ceiling: [1, 1, (c, [v]) => Math.ceil(toNumber(v))],
    round: [1, 1, (c, [v]) => round(toNumber(v))],
  };

  // ---- The parser: each rule gives a function of the context ----
  function parse(text, resolve) {
    const tokens = tokenize(text);
    let at = 0;
    const peek = (offset = 0) => tokens[at + offset];
    const is = (value, offset = 0) => { const t = peek(offset); return !!t && (t.type === "punct" || t.type === "op") && t.value === value; };
    const take = (value) => (is(value) ? (at++, true) : false);
    const need = (value) => { if (!take(value)) throw syntax(text); };

    const binary = (next, operators, apply) => () => {
      let left = next();
      for (;;) {
        const op = operators.find((o) => is(o));
        if (!op) return left;
        at++;
        const a = left, b = next();
        left = apply(op, a, b);
      }
    };
    const expression = () => or();
    const or = binary(() => and(), ["or"], (op, a, b) => (c) => toBoolean(a(c)) || toBoolean(b(c)));
    const and = binary(() => equality(), ["and"], (op, a, b) => (c) => toBoolean(a(c)) && toBoolean(b(c)));
    const equality = binary(() => relational(), ["=", "!="], (op, a, b) => (c) => compare(op, a(c), b(c)));
    const relational = binary(() => additive(), ["<", "<=", ">", ">="], (op, a, b) => (c) => compare(op, a(c), b(c)));
    const additive = binary(() => multiplicative(), ["+", "-"], (op, a, b) => (c) => (op === "+" ? toNumber(a(c)) + toNumber(b(c)) : toNumber(a(c)) - toNumber(b(c))));
    const multiplicative = binary(() => unary(), ["*", "div", "mod"], (op, a, b) => (c) => {
      const x = toNumber(a(c)), y = toNumber(b(c));
      return op === "*" ? x * y : op === "div" ? x / y : x % y;
    });
    const unary = () => {
      if (take("-")) { const value = unary(); return (c) => -toNumber(value(c)); }
      return union();
    };
    const union = binary(() => path(), ["|"], (op, a, b) => (c) => sorted([...nodeSet(a(c)), ...nodeSet(b(c))]));

    const startsPrimary = () => {
      const t = peek();
      if (!t) return false;
      if (t.type === "number" || t.type === "string" || t.type === "variable" || is("(")) return true;
      return t.type === "name" && is("(", 1) && !["node", "text", "comment", "processing-instruction"].includes(t.value);
    };
    const path = () => {
      if (startsPrimary()) {
        let source = primary();
        const filters = predicates();
        if (filters.length) { const inner = source; source = (c) => filters.reduce((set, p) => filter(set, p, c), sorted(nodeSet(inner(c)))); }
        if (is("/") || is("//")) {
          const steps = [];
          while (is("/") || is("//")) {
            if (take("//")) steps.push(anywhere);
            else at++;
            steps.push(step());
          }
          const inner = source;
          return (c) => walk(nodeSet(inner(c)), steps, c);
        }
        return source;
      }
      const steps = [];
      let rooted = false;
      if (take("//")) { rooted = true; steps.push(anywhere, step()); }
      else if (take("/")) {
        rooted = true;
        if (startsStep()) steps.push(step());
      } else steps.push(step());
      while (is("/") || is("//")) {
        if (take("//")) steps.push(anywhere);
        else at++;
        steps.push(step());
      }
      return (c) => {
        let from = c.node;
        if (rooted) {
          if (from.nodeType === 2) from = from.ownerElement || from;
          from = from.getRootNode();
        }
        return walk([from], steps, c);
      };
    };

    const startsStep = () => { const t = peek(); return !!t && (t.type === "name" || is(".") || is("..") || is("@")); };
    const anywhere = { axis: AXES["descendant-or-self"], test: () => true, filters: [], reverse: false };
    const step = () => {
      if (take(".")) return { axis: AXES.self, test: () => true, filters: [], reverse: false };
      if (take("..")) return { axis: AXES.parent, test: () => true, filters: [], reverse: false };
      let axis = "child";
      if (take("@")) axis = "attribute";
      else if (peek() && peek().type === "name" && is("::", 1)) {
        axis = peek().value;
        if (!Object.hasOwn(AXES, axis)) throw syntax(text);
        at += 2;
      }
      const t = peek();
      if (!t || t.type !== "name") throw syntax(text);
      at++;
      let test;
      if (is("(") && ["node", "text", "comment", "processing-instruction"].includes(t.value)) {
        at++;
        const target = t.value === "processing-instruction" && peek() && peek().type === "string" ? tokens[at++].value : null;
        need(")");
        test = t.value === "node" ? () => true : t.value === "text" ? (n) => n.nodeType === 3 || n.nodeType === 4 : t.value === "comment" ? (n) => n.nodeType === 8 : (n) => n.nodeType === 7 && (target === null || n.target === target);
      } else test = nodeTest(axis, t.value, resolve);
      return { axis: AXES[axis], test, filters: predicates(), reverse: axis === "ancestor" || axis === "ancestor-or-self" || axis.startsWith("preceding") };
    };
    const predicates = () => {
      const out = [];
      while (take("[")) {
        out.push(expression());
        need("]");
      }
      return out;
    };
    // The nodes of a set a predicate keeps, their positions counted in the order they are in.
    const filter = (set, predicate, context) => set.filter((node, i) => {
      const value = predicate({ ...context, node, position: i + 1, size: set.length });
      return typeof value === "number" ? value === i + 1 : toBoolean(value);
    });
    const walk = (from, steps, context) => {
      let current = from;
      for (const s of steps) {
        const out = [];
        for (const node of current) {
          let found = s.axis(node).filter(s.test);
          for (const predicate of s.filters) found = filter(found, predicate, context);
          for (const n of found) out.push(n);
        }
        current = current.length < 2 && !s.reverse ? out : sorted(out);
      }
      return current;
    };

    const primary = () => {
      const t = tokens[at++];
      if (t.type === "number" || t.type === "string") return () => t.value;
      if (t.type === "variable") throw syntax("there are no variables: $" + t.value);
      if (t.type === "punct" && t.value === "(") {
        const inner = expression();
        need(")");
        return inner;
      }
      const entry = Object.hasOwn(FUNCTIONS, t.value) ? FUNCTIONS[t.value] : null;
      if (!entry) throw syntax("no function " + t.value);
      need("(");
      const args = [];
      if (!take(")")) {
        do args.push(expression());
        while (take(","));
        need(")");
      }
      const [least, most, run] = entry;
      if (args.length < least || args.length > most) throw syntax("a wrong number of arguments to " + t.value);
      return (c) => run(c, args.map((a) => a(c)));
    };

    const result = expression();
    if (at !== tokens.length) throw syntax(text);
    return result;
  }

  // ---- The DOM's interfaces ----
  const token = Symbol("xpath");
  const TYPES = ["ANY_TYPE", "NUMBER_TYPE", "STRING_TYPE", "BOOLEAN_TYPE", "UNORDERED_NODE_ITERATOR_TYPE", "ORDERED_NODE_ITERATOR_TYPE", "UNORDERED_NODE_SNAPSHOT_TYPE", "ORDERED_NODE_SNAPSHOT_TYPE", "ANY_UNORDERED_NODE_TYPE", "FIRST_ORDERED_NODE_TYPE"];
  const results = new WeakMap(), expressions = new WeakMap();
  const of = (map, object) => {
    const s = map.get(object);
    if (!s) throw new TypeError("Illegal invocation");
    return s;
  };

  class XPathResult {
    constructor(t) { if (t !== token) throw new TypeError("Illegal constructor"); }
    get resultType() { return of(results, this).type; }
    get numberValue() { return typed(this, [1]).value; }
    get stringValue() { return typed(this, [2]).value; }
    get booleanValue() { return typed(this, [3]).value; }
    get singleNodeValue() { return typed(this, [8, 9]).value[0] || null; }
    get snapshotLength() { return typed(this, [6, 7]).value.length; }
    snapshotItem(index) { return typed(this, [6, 7]).value[index >>> 0] || null; }
    get invalidIteratorState() { const s = of(results, this); if (s.watch && s.watch.takeRecords().length) { s.invalid = true; s.watch.disconnect(); s.watch = null; } return !!s.invalid; }
    iterateNext() {
      const s = typed(this, [4, 5]);
      if (this.invalidIteratorState) throw new DOMException("The document has mutated since the result was returned.", "InvalidStateError");
      return s.value[s.next++] || null;
    }
  }
  const typed = (result, types) => {
    const s = of(results, result);
    if (!types.includes(s.type)) throw new TypeError("The result type is not the one asked for.");
    return s;
  };
  TYPES.forEach((name, value) => {
    for (const target of [XPathResult, XPathResult.prototype]) Object.defineProperty(target, name, { value, enumerable: true });
  });

  const resultOf = (run, node, type, reuse) => {
    if (!node || typeof node.nodeType !== "number") throw new TypeError("The context node is not a Node.");
    if (node.nodeType === 10 || node.nodeType === 11) throw new DOMException("The node is not a supported context node type.", "NotSupportedError");
    type = Number(type) || 0;
    const value = run({ node, position: 1, size: 1 });
    if (type === 0) type = typeof value === "number" ? 1 : typeof value === "string" ? 2 : typeof value === "boolean" ? 3 : 4;
    const s = { type, value: null, next: 0, invalid: false, watch: null };
    if (type === 1) s.value = toNumber(value);
    else if (type === 2) s.value = toText(value);
    else if (type === 3) s.value = toBoolean(value);
    else if (type >= 4 && type <= 9) {
      if (!Array.isArray(value)) throw new TypeError("The result is not a node set.");
      s.value = sorted(value);
      if (type === 4 || type === 5) {
        s.watch = new MutationObserver(() => { s.invalid = true; });
        s.watch.observe(node.getRootNode(), { subtree: true, childList: true, attributes: true, characterData: true });
      }
    } else throw new DOMException("Unknown result type.", "NotSupportedError");
    const result = reuse instanceof XPathResult ? reuse : new XPathResult(token);
    results.set(result, s);
    return result;
  };

  class XPathExpression {
    constructor(t, run) {
      if (t !== token) throw new TypeError("Illegal constructor");
      expressions.set(this, run);
    }
    evaluate(contextNode, type = 0, result = null) { return resultOf(of(expressions, this), contextNode, type, result); }
  }

  const compile = (expression, resolver) => parse(String(expression), (prefix) => {
    if (prefix === "xml") return XML;
    const namespace = !resolver ? null : typeof resolver === "function" ? resolver(prefix) : resolver.lookupNamespaceURI(prefix);
    if (namespace === null || namespace === undefined) throw new DOMException("The prefix " + prefix + " is not bound to a namespace.", "NamespaceError");
    return `${namespace}`;
  });
  const members = {
    createExpression(expression, resolver = null) { return new XPathExpression(token, compile(expression, resolver)); },
    createNSResolver(nodeResolver) { if (!(nodeResolver instanceof Node)) throw new TypeError("The argument is not a Node."); return nodeResolver; },
    evaluate(expression, contextNode, resolver = null, type = 0, result = null) { return resultOf(compile(expression, resolver), contextNode, type, result); },
  };

  class XPathEvaluator {}
  for (const proto of [XPathEvaluator.prototype, Document.prototype]) {
    for (const [name, value] of Object.entries(members)) Object.defineProperty(proto, name, { value, writable: true, enumerable: true, configurable: true });
  }
  for (const Interface of [XPathResult, XPathExpression, XPathEvaluator]) {
    Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
    Object.defineProperty(globalThis, Interface.name, { value: Interface, writable: true, configurable: true });
  }
})();
