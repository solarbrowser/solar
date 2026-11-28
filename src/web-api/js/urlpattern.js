// URLPattern (https://urlpattern.spec.whatwg.org/): a pattern for each part of a URL, written as the spec's algorithms are, with the URL parser of the program for the canonical forms.
(() => {
  "use strict";
  if (typeof globalThis.URLPattern === "function" || typeof URL !== "function") return;

  const COMPONENTS = ["protocol", "username", "password", "hostname", "port", "pathname", "search", "hash"];
  const SPECIAL = { __proto__: null, ftp: "21", file: "", http: "80", https: "443", ws: "80", wss: "443" };
  const fail = (message) => new TypeError("URLPattern: " + message);
  const text = (value) => String(value).toWellFormed();

  // ---- Tokens ----
  const isNameCode = (c, first) => (first ? /^[$_\p{ID_Start}]$/u : /^[$_‌‍\p{ID_Continue}]$/u).test(c);
  const isAscii = (c) => c.charCodeAt(0) < 128;

  function tokenize(input, lenient) {
    const chars = Array.from(input), tokens = [];
    let i = 0, index = 0;
    const offsets = [];
    for (const c of chars) { offsets.push(index); index += c.length; }
    offsets.push(index);
    const add = (type, from, next, value) => { tokens.push({ type, index: offsets[from], value }); i = next; };
    const invalid = (from, next, why) => {
      if (!lenient) throw fail(why);
      add("invalid-char", from, next, chars.slice(from, next).join(""));
    };
    while (i < chars.length) {
      const c = chars[i], start = i;
      if (c === "*") add("asterisk", i, i + 1, c);
      else if (c === "+" || c === "?") add("other-modifier", i, i + 1, c);
      else if (c === "\\") {
        if (i === chars.length - 1) invalid(i, i + 1, "a trailing backslash");
        else add("escaped-char", i, i + 2, chars[i + 1]);
      } else if (c === "{") add("open", i, i + 1, c);
      else if (c === "}") add("close", i, i + 1, c);
      else if (c === ":") {
        let end = i + 1;
        while (end < chars.length && isNameCode(chars[end], end === i + 1)) end++;
        if (end === i + 1) invalid(start, i + 1, "a missing name");
        else add("name", start, end, chars.slice(i + 1, end).join(""));
      } else if (c === "(") {
        let depth = 1, at = i + 1, error = null;
        while (at < chars.length) {
          const r = chars[at];
          if (!isAscii(r) || (at === i + 1 && r === "?")) { error = "a bad regular expression"; break; }
          if (r === "\\") {
            if (at === chars.length - 1 || !isAscii(chars[at + 1])) { error = "a bad escape in a regular expression"; break; }
            at += 2;
            continue;
          }
          if (r === ")") {
            if (--depth === 0) { at++; break; }
          } else if (r === "(") {
            depth++;
            if (chars[at + 1] !== "?") { error = "a capturing group in a regular expression"; break; }
          }
          at++;
        }
        if (!error && depth !== 0) error = "an unclosed regular expression";
        if (!error && at - i - 2 === 0) error = "an empty regular expression";
        if (error) invalid(start, i + 1, error);
        else add("regexp", start, at, chars.slice(i + 1, at - 1).join(""));
      } else add("char", i, i + 1, c);
    }
    tokens.push({ type: "end", index: offsets[chars.length], value: "" });
    return tokens;
  }

  // ---- Parts ----
  const escapeRegexp = (s) => s.replace(/[.+*?^${}()[\]|/\\]/g, "\\$&");
  const escapePattern = (s) => s.replace(/[+*?:{}()\\]/g, "\\$&");
  const segmentRegexp = (options) => "[^" + escapeRegexp(options.delimiter) + "]+?";
  const modifierText = { none: "", optional: "?", "zero-or-more": "*", "one-or-more": "+" };

  function parse(input, options, encode) {
    const tokens = tokenize(input, false), parts = [], segment = segmentRegexp(options);
    let pending = "", at = 0, numeric = 0;
    const take = (type) => (tokens[at].type === type ? tokens[at++] : null);
    const required = (type) => { if (!take(type)) throw fail("expected " + type + " in " + input); };
    const modifier = () => take("other-modifier") || take("asterisk");
    const consumeText = () => {
      let out = "", token;
      while ((token = take("char") || take("escaped-char"))) out += token.value;
      return out;
    };
    const regexpOrWildcard = (name) => take("regexp") || (name ? null : take("asterisk"));
    const flush = () => {
      if (pending === "") return;
      parts.push({ type: "fixed", value: encode(pending), modifier: "none", name: "", prefix: "", suffix: "" });
      pending = "";
    };
    const addPart = (prefix, name, pattern, suffix, mod) => {
      const kind = !mod ? "none" : mod.value === "?" ? "optional" : mod.value === "*" ? "zero-or-more" : "one-or-more";
      if (!name && !pattern && kind === "none") { pending += prefix; return; }
      flush();
      if (!name && !pattern) {
        if (prefix !== "") parts.push({ type: "fixed", value: encode(prefix), modifier: kind, name: "", prefix: "", suffix: "" });
        return;
      }
      let value = !pattern ? segment : pattern.type === "asterisk" ? ".*" : pattern.value;
      let type = "regexp";
      if (value === segment) { type = "segment-wildcard"; value = ""; }
      else if (value === ".*") { type = "full-wildcard"; value = ""; }
      const called = name ? name.value : String(numeric++);
      if (parts.some((p) => p.name === called)) throw fail("the name " + called + " is used twice");
      parts.push({ type, value, modifier: kind, name: called, prefix: encode(prefix), suffix: encode(suffix) });
    };
    while (at < tokens.length) {
      const char = take("char");
      let name = take("name");
      let pattern = regexpOrWildcard(name);
      if (name || pattern) {
        let prefix = char ? char.value : "";
        if (prefix !== "" && prefix !== options.prefix) { pending += prefix; prefix = ""; }
        flush();
        addPart(prefix, name, pattern, "", modifier());
        continue;
      }
      const fixed = char || take("escaped-char");
      if (fixed) { pending += fixed.value; continue; }
      if (take("open")) {
        const prefix = consumeText();
        name = take("name");
        pattern = regexpOrWildcard(name);
        const suffix = consumeText();
        required("close");
        addPart(prefix, name, pattern, suffix, modifier());
        continue;
      }
      flush();
      required("end");
    }
    return parts;
  }

  function regexpOf(parts, options) {
    let out = "^";
    const names = [];
    for (const part of parts) {
      const mod = modifierText[part.modifier];
      if (part.type === "fixed") {
        out += part.modifier === "none" ? escapeRegexp(part.value) : "(?:" + escapeRegexp(part.value) + ")" + mod;
        continue;
      }
      names.push(part.name);
      const value = part.type === "segment-wildcard" ? segmentRegexp(options) : part.type === "full-wildcard" ? ".*" : part.value;
      const single = part.modifier === "none" || part.modifier === "optional";
      if (part.prefix === "" && part.suffix === "") {
        out += single ? "(" + value + ")" + mod : "((?:" + value + ")" + mod + ")";
        continue;
      }
      const prefix = escapeRegexp(part.prefix), suffix = escapeRegexp(part.suffix);
      if (single) { out += "(?:" + prefix + "(" + value + ")" + suffix + ")" + mod; continue; }
      out += "(?:" + prefix + "((?:" + value + ")(?:" + suffix + prefix + "(?:" + value + "))*)" + suffix + ")";
      if (part.modifier === "zero-or-more") out += "?";
    }
    return [out + "$", names];
  }

  function patternOf(parts, options) {
    let out = "";
    parts.forEach((part, index) => {
      const previous = parts[index - 1], next = parts[index + 1];
      if (part.type === "fixed") {
        out += part.modifier === "none" ? escapePattern(part.value) : "{" + escapePattern(part.value) + "}" + modifierText[part.modifier];
        return;
      }
      const custom = !/^[0-9]/.test(part.name);
      let grouped = part.suffix !== "" || (part.prefix !== "" && part.prefix !== options.prefix);
      if (!grouped && custom && part.type === "segment-wildcard" && part.modifier === "none" && next && next.prefix === "" && next.suffix === "") {
        grouped = next.type === "fixed" ? next.value !== "" && isNameCode(String.fromCodePoint(next.value.codePointAt(0)), false) : /^[0-9]/.test(next.name);
      }
      if (!grouped && part.prefix === "" && previous && previous.type === "fixed" && options.prefix !== "" && previous.value.endsWith(options.prefix)) grouped = true;
      if (grouped) out += "{";
      out += escapePattern(part.prefix);
      if (custom) out += ":" + part.name;
      if (part.type === "regexp") out += "(" + part.value + ")";
      else if (part.type === "segment-wildcard" && !custom) out += "(" + segmentRegexp(options) + ")";
      else if (part.type === "full-wildcard") {
        if (!custom && (!previous || previous.type === "fixed" || previous.modifier !== "none" || grouped || part.prefix !== "")) out += "*";
        else out += "(.*)";
      }
      if (part.type === "segment-wildcard" && custom && part.suffix !== "" && isNameCode(String.fromCodePoint(part.suffix.codePointAt(0)), false)) out += "\\";
      out += escapePattern(part.suffix);
      if (grouped) out += "}";
      out += modifierText[part.modifier];
    });
    return out;
  }

  function compile(input, encode, options) {
    const parts = parse(input, options, encode);
    const [source, names] = regexpOf(parts, options);
    let regexp;
    try { regexp = new RegExp(source, options.ignoreCase ? "vi" : "v"); } catch (e) { throw fail("a bad regular expression in " + input); }
    return { pattern: patternOf(parts, options), regexp, names, groups: parts.some((p) => p.type === "regexp") };
  }

  // ---- Canonical forms ----
  const dummy = () => new URL("https://solar-pattern.invalid/");
  const canonical = {
    protocol(value) {
      if (value === "") return "";
      if (!/^[a-zA-Z\t\n\r][a-zA-Z0-9+\-.\t\n\r]*$/.test(value)) throw fail("a bad protocol " + value);
      return value.replace(/[\t\n\r]/g, "").toLowerCase();
    },
    username(value) { const u = dummy(); u.username = value; return u.username; },
    password(value) { const u = dummy(); u.password = value; return u.password; },
    hostname(value) {
      if (value === "") return "";
      const stripped = value.replace(/[\t\n\r]/g, "");
      const end = stripped.search(/[/?#\\]/);
      const host = end < 0 ? stripped : stripped.slice(0, end);
      if (/[\0 :<>@^|]/.test(host.replace(/^\[.*\]$/, ""))) throw fail("a bad hostname " + value);
      try { return new URL("https://" + host).hostname; } catch (e) { throw fail("a bad hostname " + value); }
    },
    ipv6(value) {
      if (/[^0-9a-fA-F[\]:]/.test(value)) throw fail("a bad IPv6 address " + value);
      return value.toLowerCase();
    },
    port(value, protocol) {
      if (value === "") return "";
      const digits = /^[0-9]*/.exec(value.replace(/[\t\n\r]/g, ""))[0];
      if (digits === "" || Number(digits) > 65535) throw fail("a bad port " + value);
      const port = String(Number(digits));
      return protocol !== undefined && SPECIAL[protocol] === port ? "" : port;
    },
    pathname(value) {
      if (value === "") return "";
      const slash = value[0] === "/";
      const u = dummy();
      u.pathname = slash ? value : "/-" + value;
      return slash ? u.pathname : u.pathname.slice(2);
    },
    opaquePathname(value) {
      if (value === "") return "";
      return new URL("data:-" + value + "#").pathname.slice(1);
    },
    search(value) {
      if (value === "") return "";
      const u = dummy();
      u.search = "?" + value;
      return u.search.slice(1);
    },
    hash(value) {
      if (value === "") return "";
      const u = dummy();
      u.hash = "#" + value;
      return u.hash.slice(1);
    },
  };

  // ---- URLPatternInit ----
  const partsOf = (url) => ({
    protocol: url.protocol.slice(0, -1), username: url.username, password: url.password, hostname: url.hostname, port: url.port,
    pathname: url.pathname, search: url.search.slice(1), hash: url.hash.slice(1),
  });
  const hasOpaquePath = (url) => !url.pathname.startsWith("/") && !url.host;

  function readInit(value) {
    const init = {};
    if (value === undefined || value === null) return init;
    for (const name of ["baseURL", "hash", "hostname", "password", "pathname", "port", "protocol", "search", "username"]) {
      const member = value[name];
      if (member !== undefined) init[name] = text(member);
    }
    return init;
  }

  // `pattern`: the values are patterns (what a base URL gives is escaped, and nothing is canonicalized yet).
  function processInit(init, pattern, defaults) {
    const result = { ...defaults };
    let base = null;
    if (init.baseURL !== undefined) {
      try { base = new URL(init.baseURL); } catch (e) { throw fail("a bad base URL " + init.baseURL); }
      const from = partsOf(base);
      const keep = (value) => (pattern ? escapePattern(value) : value);
      const none = (...names) => names.every((name) => init[name] === undefined);
      if (none("protocol")) result.protocol = keep(from.protocol);
      if (!pattern && none("protocol", "hostname", "port", "username")) result.username = keep(from.username);
      if (!pattern && none("protocol", "hostname", "port", "username", "password")) result.password = keep(from.password);
      if (none("protocol", "hostname")) result.hostname = keep(from.hostname);
      if (none("protocol", "hostname", "port")) result.port = keep(from.port);
      if (none("protocol", "hostname", "port", "pathname")) result.pathname = keep(from.pathname);
      if (none("protocol", "hostname", "port", "pathname", "search")) result.search = keep(from.search);
      if (none("protocol", "hostname", "port", "pathname", "search", "hash")) result.hash = keep(from.hash);
    }
    if (init.protocol !== undefined) {
      const value = init.protocol.replace(/:$/, "");
      result.protocol = pattern ? value : canonical.protocol(value);
    }
    for (const name of ["username", "password", "hostname"]) if (init[name] !== undefined) result[name] = pattern ? init[name] : canonical[name](init[name]);
    if (init.port !== undefined) result.port = pattern ? init.port : canonical.port(init.port, result.protocol);
    if (init.pathname !== undefined) {
      let path = init.pathname;
      const absolute = path !== "" && (path[0] === "/" || (pattern && path.length > 1 && (path.startsWith("\\/") || path.startsWith("{/"))));
      if (base && !hasOpaquePath(base) && !absolute) {
        const slash = base.pathname.lastIndexOf("/");
        if (slash >= 0) {
          const head = base.pathname.slice(0, slash + 1);
          path = (pattern ? escapePattern(head) : head) + path;
        }
      }
      if (!pattern) path = !result.protocol || result.protocol in SPECIAL ? canonical.pathname(path) : canonical.opaquePathname(path);
      result.pathname = path;
    }
    if (init.search !== undefined) {
      const value = init.search.replace(/^\?/, "");
      result.search = pattern ? value : canonical.search(value);
    }
    if (init.hash !== undefined) {
      const value = init.hash.replace(/^#/, "");
      result.hash = pattern ? value : canonical.hash(value);
    }
    return result;
  }

  // ---- The constructor string ----
  const DEFAULTS = { delimiter: "", prefix: "", ignoreCase: false };
  const matchesSpecial = (component) => Object.keys(SPECIAL).some((scheme) => component.regexp.test(scheme));

  function parseString(input) {
    const tokens = tokenize(input, true), result = {};
    let state = "init", at = 0, start = 0, step = 1, depth = 0, brackets = 0, special = false;
    const safe = (i) => tokens[i < tokens.length ? i : tokens.length - 1];
    const is = (i, value) => { const t = safe(i); return t.value === value && (t.type === "char" || t.type === "escaped-char" || t.type === "invalid-char"); };
    const isSearch = () => {
      if (is(at, "?")) return true;
      if (safe(at).value !== "?") return false;
      if (at === 0) return true;
      return !["name", "regexp", "close", "asterisk"].includes(safe(at - 1).type);
    };
    const component = () => input.slice(safe(start).index, tokens[at].index);
    const rewind = () => { at = start; step = 0; };
    const rewindTo = (next) => { rewind(); state = next; };
    const change = (next, skip) => {
      if (state !== "init" && state !== "authority" && state !== "done") result[state] = component();
      if (state !== "init" && next !== "done") {
        const before = (list) => list.includes(state);
        if (before(["protocol", "authority", "username", "password"]) && ["port", "pathname", "search", "hash"].includes(next) && result.hostname === undefined) result.hostname = "";
        if (before(["protocol", "authority", "username", "password", "hostname", "port"]) && (next === "search" || next === "hash") && result.pathname === undefined) result.pathname = special ? "/" : "";
        if (before(["protocol", "authority", "username", "password", "hostname", "port", "pathname"]) && next === "hash" && result.search === undefined) result.search = "";
      }
      state = next;
      at += skip;
      start = at;
      step = 0;
    };
    for (; at < tokens.length; at += step) {
      step = 1;
      if (tokens[at].type === "end") {
        if (state === "init") {
          rewind();
          if (is(at, "#")) change("hash", 1);
          else if (isSearch()) change("search", 1);
          else change("pathname", 0);
          continue;
        }
        if (state === "authority") { rewindTo("hostname"); continue; }
        change("done", 0);
        break;
      }
      if (tokens[at].type === "open") { depth++; continue; }
      if (depth > 0) {
        if (tokens[at].type === "close") depth--;
        else continue;
      }
      switch (state) {
        case "init":
          if (is(at, ":")) rewindTo("protocol");
          break;
        case "protocol":
          if (is(at, ":")) {
            special = matchesSpecial(compile(component(), canonical.protocol, DEFAULTS));
            if (is(at + 1, "/") && is(at + 2, "/")) change("authority", 3);
            else if (special) change("authority", 1);
            else change("pathname", 1);
          }
          break;
        case "authority":
          if (is(at, "@")) rewindTo("username");
          else if (is(at, "/") || isSearch() || is(at, "#")) rewindTo("hostname");
          break;
        case "username":
          if (is(at, ":")) change("password", 1);
          else if (is(at, "@")) change("hostname", 1);
          break;
        case "password":
          if (is(at, "@")) change("hostname", 1);
          break;
        case "hostname":
          if (is(at, "[")) brackets++;
          else if (is(at, "]")) brackets--;
          else if (is(at, ":") && brackets === 0) change("port", 1);
          else if (is(at, "/")) change("pathname", 0);
          else if (isSearch()) change("search", 1);
          else if (is(at, "#")) change("hash", 1);
          break;
        case "port":
          if (is(at, "/")) change("pathname", 0);
          else if (isSearch()) change("search", 1);
          else if (is(at, "#")) change("hash", 1);
          break;
        case "pathname":
          if (isSearch()) change("search", 1);
          else if (is(at, "#")) change("hash", 1);
          break;
        case "search":
          if (is(at, "#")) change("hash", 1);
          break;
      }
      if (state === "done") break;
    }
    if (result.hostname !== undefined && result.port === undefined) result.port = "";
    return result;
  }

  // ---- URLPattern ----
  const state = new WeakMap();
  const of = (pattern) => {
    const s = state.get(pattern);
    if (!s) throw new TypeError("Illegal invocation");
    return s;
  };

  function match(pattern, input, baseURL) {
    const compiled = of(pattern);
    let values, inputs;
    if (input === undefined || input === null || typeof input === "object") {
      if (baseURL !== undefined) throw fail("a base URL cannot go with an object input");
      const init = readInit(input);
      inputs = [input === undefined || input === null ? {} : input];
      const empty = Object.fromEntries(COMPONENTS.map((name) => [name, ""]));
      try { values = processInit(init, false, empty); } catch (e) { return null; }
    } else {
      const url = text(input);
      inputs = [url];
      let base;
      if (baseURL !== undefined) {
        inputs.push(text(baseURL));
        try { base = new URL(inputs[1]).href; } catch (e) { return null; }
      }
      try { values = partsOf(new URL(url, base)); } catch (e) { return null; }
    }
    const result = { inputs };
    for (const name of COMPONENTS) {
      const component = compiled[name];
      const found = component.regexp.exec(values[name]);
      if (!found) return null;
      result[name] = { input: values[name], groups: Object.fromEntries(component.names.map((group, i) => [group, found[i + 1]])) };
    }
    return result;
  }

  class URLPattern {
    constructor(input, second, third) {
      let baseURL, options;
      if (second !== null && typeof second === "object") options = second;
      else {
        baseURL = second === undefined ? undefined : text(second);
        options = third;
      }
      const ignoreCase = !!(options && options.ignoreCase);
      let init;
      if (input !== undefined && input !== null && typeof input !== "object") {
        init = parseString(text(input));
        if (baseURL === undefined && init.protocol === undefined) throw fail("a relative pattern needs a base URL");
        if (baseURL !== undefined) init.baseURL = baseURL;
      } else {
        if (baseURL !== undefined) throw fail("a base URL cannot go with an object input");
        init = readInit(input);
      }
      const processed = processInit(init, true, {});
      for (const name of COMPONENTS) if (processed[name] === undefined) processed[name] = "*";
      if (processed.protocol in SPECIAL && processed.port === SPECIAL[processed.protocol]) processed.port = "";
      const s = {};
      s.protocol = compile(processed.protocol, canonical.protocol, DEFAULTS);
      s.username = compile(processed.username, canonical.username, DEFAULTS);
      s.password = compile(processed.password, canonical.password, DEFAULTS);
      const host = processed.hostname;
      const ipv6 = host.length > 1 && (host[0] === "[" || host.startsWith("{[") || host.startsWith("\\["));
      s.hostname = compile(host, ipv6 ? canonical.ipv6 : canonical.hostname, { delimiter: ".", prefix: "", ignoreCase: false });
      s.port = compile(processed.port, (value) => canonical.port(value), DEFAULTS);
      s.pathname = matchesSpecial(s.protocol)
        ? compile(processed.pathname, canonical.pathname, { delimiter: "/", prefix: "/", ignoreCase })
        : compile(processed.pathname, canonical.opaquePathname, { delimiter: "", prefix: "", ignoreCase });
      s.search = compile(processed.search, canonical.search, { delimiter: "", prefix: "", ignoreCase });
      s.hash = compile(processed.hash, canonical.hash, { delimiter: "", prefix: "", ignoreCase });
      state.set(this, s);
    }
    test(input = {}, baseURL) { return match(this, input, baseURL) !== null; }
    exec(input = {}, baseURL) { return match(this, input, baseURL); }
    get hasRegExpGroups() { const s = of(this); return COMPONENTS.some((name) => s[name].groups); }
  }
  for (const name of COMPONENTS) Object.defineProperty(URLPattern.prototype, name, { get() { return of(this)[name].pattern; }, enumerable: true, configurable: true });
  for (const name of ["test", "exec", "hasRegExpGroups"]) Object.defineProperty(URLPattern.prototype, name, { enumerable: true });
  Object.defineProperty(URLPattern.prototype, Symbol.toStringTag, { value: "URLPattern", configurable: true });
  Object.defineProperty(globalThis, "URLPattern", { value: URLPattern, writable: true, configurable: true });
})();
