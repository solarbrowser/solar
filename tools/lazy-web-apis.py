#!/usr/bin/env python3
# Writes src/html/LazyWebApis.inc: the Web API files of src/web-api/js that a window runs only when a page first uses what they define.
#
#   SOLAR_LAZY_AUDIT=1 build/WptTest tests/wpt/css/solar-perf/tmp/empty.html 2> audit.txt
#   SOLAR_LAZY_AUDIT=1 build/WptTest tests/wpt/css/solar-perf/tmp/empty.https.html 2> audit-secure.txt
#   tools/lazy-web-apis.py audit.txt audit-secure.txt > src/html/LazyWebApis.inc
#   (build, then, until it says nothing:)
#   SOLAR_LAZY_LOG=1 build/WptTest tests/wpt/css/solar-perf/tmp/empty.html tests/wpt/css/solar-perf/tmp/empty.https.html 2>> loaded.txt
#   tools/lazy-web-apis.py audit.txt audit-secure.txt loaded.txt > src/html/LazyWebApis.inc
#
# A window of a secure context (https) has more (caches, cookieStore...): what only the second audit saw is stood in for only there. A file
# whose start calls the program differently in the two stays eager.
# loaded.txt names the files that ran anyway as the window was made (another file read what they define): they stay eager, since waiting
# would only cost the stand-ins.
#
# The audit (src/html/JsHtml.cpp, kLazyAuditBefore) runs each file as a script of its own and says what it added to and changed on the
# window, its interfaces, their prototypes and the window's objects, what it took away, and which of the program's helpers it called. A file
# is made to wait when all it did was add and change properties of objects that were there before it: each such property is then a stand-in
# that runs the file when it is first read, written or asked about (Embed::MarkLazyStub). It stays eager when it calls the program as it
# starts (a helper the program calls later, a tag it watches), takes away something other than one of the program's helpers, defines
# nothing here (what it defines depends on what the program gives it, which this audit does not see), adds a symbol, or touches an object
# another waiting file makes, puts something on the navigator itself (zz-browser-shape.js reads it), or reads a helper only the browser's
# own window has (src/gui). Some files stay eager for reasons the audit cannot see: EAGER says why.
import json, re, sys, os

EAGER = {
    "canvas.js": "it puts getContext on HTMLCanvasElement where the program can draw, which the audit (in the test runner, with no drawing) does not see",
    "storage.js": "zz-element-extras.js adds to TaskPriorityChangeEvent, which it defines",
    "texttrack.js": "it wraps appendChild, insertBefore and replaceChild of every node, so the first of them would run it",
    "cookies.js": "it only changes document.cookie, which most pages read",
    "zz-browser-shape.js": "it replaces what the navigator says",
    "mediasession.js": "zz-browser-shape.js moves what it puts on the navigator to Navigator.prototype, reading it",
    "invokers.js": "zz-element-extras.js reads every interface whose name ends in Event, which CommandEvent does",
}
# The files kLazyWebApis in JsHtml.cpp lists by hand.
ALIASES = {"global", "window", "self", "frames", "top", "parent"}
BY_HAND = {"xpath.js", "urlpattern.js", "webrtc.js", "indexeddb.js", "observable.js", "websocketstream.js", "locks.js", "compression.js"}

loaded = set()
if len(sys.argv) > 3:
    for line in open(sys.argv[3], encoding="utf-8"):
        if line.startswith("LAZY webapi:"):
            loaded.add(line.strip()[len("LAZY webapi:"):])
def audit(path):
    return [json.loads(line[len("LAZYAUDIT "):]) for line in open(path, encoding="utf-8") if line.startswith("LAZYAUDIT ")]
rows = audit(sys.argv[1])
secure_rows = {r["file"]: r for r in audit(sys.argv[2])}
src_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "web-api", "js")

# The helpers only the browser's window has (src/gui): a file that reads one does more there than the audit sees.
gui_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "gui")
gui_natives = set()
for name in os.listdir(gui_dir):
    if name.endswith(".cpp"):
        gui_natives |= set(re.findall(r'DefineGlobalFunction\(ctx, "(__solar[A-Za-z0-9_]+)"', open(os.path.join(gui_dir, name), encoding="utf-8").read()))

definer = {}
def secure_rows_added(f):
    return secure_rows[f]["added"] if f in secure_rows else []
for r in rows:
    for path, key, _ in r["added"] + secure_rows_added(r["file"]):
        if path == "globalThis":
            definer.setdefault(key, r["file"])

def expr(path):
    if path.startswith("@"):
        return path[1:]
    return path

out = []
touched = {}
for r in rows:
    f = r["file"]
    if f in BY_HAND or f == "epilogue" or f in EAGER or f in loaded:
        continue
    sr = secure_rows[f]
    if r["error"] or r["calls"] or sr["error"] or sr["calls"]:
        continue
    if [x for x in sr["removed"] if x[0] not in ALIASES and not (x[0] == "globalThis" and x[1].startswith("__solar"))]:
        continue
    if [x for x in r["removed"] if x[0] not in ALIASES and not (x[0] == "globalThis" and x[1].startswith("__solar"))]:
        continue
    def props_of(row):
        out = [(p, k, e, False) for p, k, e in row["added"]] + [(p, k, e, True) for p, k, e in row["changed"]]
        # (The engine's own names for the global object, which the window takes away, are the window.)
        return [x for x in out if x[0] not in ALIASES]
    plain = props_of(r)
    seen = {(p, k) for p, k, _, _ in plain}
    if not seen.issubset({(p, k) for p, k, _, _ in props_of(sr)}):
        continue
    props = [x + (False,) for x in plain] + [x + (True,) for x in props_of(sr) if (x[0], x[1]) not in seen]
    if not props or any(k.startswith("@@") for _, k, _, _, _ in props):
        continue
    # (zz-browser-shape.js moves what is on the navigator itself to Navigator.prototype, reading each.)
    if any(p == "@navigator" for p, _, _, _, _ in props):
        continue
    text = open(os.path.join(src_dir, f), encoding="utf-8").read()
    if set(re.findall(r"__solar[A-Za-z0-9_]+", text)) & gui_natives:
        continue
    if any(p.split(".")[0].lstrip("@") in definer and definer[p.split(".")[0].lstrip("@")] != f for p, _, _, _, _ in props):
        continue
    if any((p, k) in touched for p, k, _, _, _ in props):
        continue
    for p, k, _, _, _ in props:
        touched[(p, k)] = f
    groups = {}
    for p, k, e, changed, secure in props:
        groups.setdefault((p, bool(e), changed, secure), []).append(k)
    js = lambda b: "true" if b else "false"
    specs = ", ".join('[%s, "%s", %s, %s%s]' % (expr(p), " ".join(ks), js(e), js(c), ", true" if sec else "") for (p, e, c, sec), ks in groups.items())
    own = sorted({k for p, k in r["removed"] + sr["removed"] if p == "globalThis" and k.startswith("__solar")})
    # (What it takes away it read first, by a name it may make: "__solarCache" + "Open".)
    helpers = sorted(set(re.findall(r"__solar[A-Za-z0-9_]+", text)) | set(own))
    out.append('  {"%s", R"([%s])", "%s", "%s"},' % (f, specs, " ".join(helpers), " ".join(own)))

print("// Generated by tools/lazy-web-apis.py from the audit of an empty page (see there); do not edit.")
print("\n".join(out))
