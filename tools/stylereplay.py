#!/usr/bin/env python3
"""The style and layout work of a real page load, played again without the network and without the page's script.

    tools/stylereplay.py record <name> <url> [--seconds 18]
    tools/stylereplay.py play <name> [--runs 3] [--binary ./solar]

`record` loads the page with SOLAR_STYLE_RECORD (see include/solar/css/StyleRecord.h). `play` applies the same changes and asks the same questions in the same order, and
prints the time they took. A recording holds what the site sent: it is kept under ~/.cache/solar-replay (SOLAR_REPLAY_DIR), not in the repository."""

import argparse
import os
import signal
import statistics
import subprocess
import sys
import tempfile
import time

RECORDINGS = os.environ.get("SOLAR_REPLAY_DIR") or os.path.expanduser("~/.cache/solar-replay")

PAGE = """<!doctype html>
<meta charset="utf-8">
<script src="{data}"></script>
<script>
"use strict";
(() => {{
  // (The sheets are in style elements of the replay's own, as most of a page's are: constructed sheets would have every rule added style the whole page again.)
  const nodes = new Map(), sheets = new Map(), holders = new Set();
  const counts = {{ q: 0, l: 0, errors: 0, skipped: 0 }}, took = {{ q: 0, l: 0, change: 0 }};
  // What would fetch, run or navigate is left out; the element stays, for the selectors.
  const dropped = {{ img: ["src", "srcset"], video: ["src", "poster", "autoplay"], audio: ["src", "autoplay"], source: ["src", "srcset"], input: ["src", "autofocus"], link: ["href"], script: ["src"] }};
  const replaced = new Set(["iframe", "frame", "object", "embed", "base", "meta"]);
  const neutral = (text) => text.replace(/url\\(\\s*(?!['"]?(?:data:|#))(?:"[^"]*"|'[^']*'|[^)]*)\\)/gi, 'url("data:,")');

  const setAttributes = (el, list, tag) => {{
    const no = dropped[tag] || [];
    const wanted = new Map(list.filter(([name]) => !name.startsWith("on") && !no.includes(name)));
    for (const name of [...el.getAttributeNames()]) if (!wanted.has(name) && !(tag === "script" && name === "type")) el.removeAttribute(name);
    for (const [name, value] of wanted) {{
      if (tag === "script" && name === "type") continue;
      try {{ if (el.getAttribute(name) !== value) el.setAttribute(name, name === "style" ? neutral(value) : value); }} catch (e) {{ counts.errors++; }}
    }}
  }};

  const make = (spec, inShadow) => {{
    if (typeof spec === "number") return nodes.get(spec) || null;
    if (spec.x !== undefined) {{
      const text = document.createTextNode(spec.x);
      nodes.set(spec.i, text);
      return text;
    }}
    const tag = replaced.has(spec.t) && !spec.n ? "x-" + spec.t : spec.t;
    let el;
    try {{ el = spec.n ? document.createElementNS(spec.n, tag) : document.createElement(tag); }} catch (e) {{ counts.errors++; el = document.createElement("x-unknown"); }}
    nodes.set(spec.i, el);
    if (tag === "script") el.type = "x/not-run";
    setAttributes(el, spec.a, tag);
    if (spec.s) {{
      try {{
        const root = el.attachShadow({{ mode: "open" }});
        nodes.set(spec.s.i, root);
        setChildren(root, spec.s.c, true);
      }} catch (e) {{ counts.errors++; }}
    }}
    // (The sheets of the document are given apart: the text of its style elements is not put in them. A shadow tree's style elements are its sheets.)
    if (!(tag === "style" && !inShadow) && tag !== "script") setChildren(el, spec.c, inShadow);
    return el;
  }};

  const setChildren = (parent, specs, inShadow) => {{
    const wanted = specs.map((spec) => make(spec, inShadow)).filter(Boolean);
    const own = (node) => {{ while (node && holders.has(node)) node = node.nextSibling; return node; }};
    let at = own(parent.firstChild);
    for (const node of wanted) {{
      if (node === at) {{ at = own(at.nextSibling); continue; }}
      try {{ parent.insertBefore(node, at); }} catch (e) {{ counts.errors++; }}
    }}
    while (at) {{
      const next = own(at.nextSibling);
      parent.removeChild(at);
      at = next;
    }}
  }};

  const ruleTexts = (rules) => rules.filter((text) => !/^\\s*@(font-face|import|namespace)/i.test(text)).map(neutral);

  const inShadowTree = (node) => node.getRootNode() !== document;

  const apply = (op) => {{
    switch (op.o) {{
      case "root": {{
        const spec = op.c, root = document.documentElement;
        nodes.set(spec.i, root);
        setAttributes(root, spec.a, spec.t);
        setChildren(root, spec.c, false);
        break;
      }}
      case "a": {{ const el = nodes.get(op.i); if (el) setAttributes(el, op.a, el.localName); break; }}
      case "c": {{
        const parent = nodes.get(op.i);
        if (parent && parent.localName !== "script" && !(parent.localName === "style" && !inShadowTree(parent))) setChildren(parent, op.c, parent.nodeType === 11 || inShadowTree(parent));
        break;
      }}
      case "t": {{ const node = nodes.get(op.i); if (node) node.data = op.x; break; }}
      case "sheet": {{
        let holder = sheets.get(op.i);
        if (!holder) {{
          sheets.set(op.i, (holder = document.createElement("style")));
          holders.add(holder);
        }}
        if (op.m) holder.media = op.m;
        holder.textContent = ruleTexts(op.r).join("\\n");
        break;
      }}
      case "rules": {{
        const holder = sheets.get(op.i);
        if (!holder || !holder.sheet) break;
        for (const text of ruleTexts(op.r)) {{
          try {{ holder.sheet.insertRule(text, holder.sheet.cssRules.length); }} catch (e) {{ counts.errors++; }}
        }}
        break;
      }}
      case "sheets": {{
        const wanted = op.l.map((id) => sheets.get(id)).filter(Boolean);
        for (const holder of holders) if (holder.isConnected && !wanted.includes(holder)) holder.remove();
        let at = [...document.documentElement.children].find((node) => holders.has(node)) || null;
        for (const holder of wanted) {{
          if (holder === at) {{ do at = at.nextSibling; while (at && !holders.has(at)); continue; }}
          document.documentElement.insertBefore(holder, at);
        }}
        break;
      }}
    }}
  }};

  // Where the page had a frame, one is let go by: transitions run and end as they did, instead of piling up in one long task. What is timed is the operations alone.
  const run = async () => {{
    for (const op of OPS) {{
      if (op.o === "l" && op.c === "frame") await new Promise((resolve) => requestAnimationFrame(() => setTimeout(resolve, 0)));
      const from = performance.now();
      try {{
        if (op.o === "q") {{
          const el = nodes.get(op.i);
          if (el && el.isConnected) {{ getComputedStyle(el, op.ps ? "::" + op.ps : null).getPropertyValue(op.p); counts.q++; }}
          else counts.skipped++;
        }} else if (op.o === "l") {{
          void document.documentElement.offsetHeight;
          counts.l++;
        }} else {{
          apply(op);
        }}
      }} catch (e) {{
        counts.errors++;
      }}
      took[op.o === "q" || op.o === "l" ? op.o : "change"] += performance.now() - from;
    }}
    const total = took.q + took.l + took.change;
    console.log("REPLAY total " + total.toFixed(0) + " reads " + counts.q + " " + took.q.toFixed(0) + " layouts " + counts.l + " " + took.l.toFixed(0) + " changes " + took.change.toFixed(0) +
                " elements " + document.getElementsByTagName("*").length + " skipped " + counts.skipped + " errors " + counts.errors);
  }};
  window.addEventListener("load", () => setTimeout(run, 100));
}})();
</script>
<body></body>
"""


def environment(**more):
    scratch = tempfile.mkdtemp(prefix="solar-replay-")
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", SDL_AUDIO_DRIVER="dummy", SOLAR_GUI_CPU="1", SOLAR_SANDBOX="off",
               SOLAR_IDB_DIR=scratch, SOLAR_SETTINGS_FILE=os.path.join(scratch, "settings"))
    env.update(more)
    return env


def stop(process):
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    process.wait()


def record(args):
    os.makedirs(RECORDINGS, exist_ok=True)
    path = os.path.join(RECORDINGS, args.name + ".rec")
    process = subprocess.Popen([args.binary, args.url], env=environment(SOLAR_STYLE_RECORD=path), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    time.sleep(args.seconds)
    stop(process)
    with open(path, encoding="utf-8", errors="replace") as recording:
        lines = recording.read().split("\n")[:-1]  # (the last line may be cut where the page was stopped)
    with open(os.path.join(RECORDINGS, args.name + ".js"), "w", encoding="utf-8") as data:
        data.write("const OPS = [\n" + ",\n".join(lines) + "\n];\n")
    with open(os.path.join(RECORDINGS, args.name + ".html"), "w", encoding="utf-8") as page:
        page.write(PAGE.format(data=args.name + ".js"))
    kinds = {}
    for line in lines:
        kind = line[6:].split('"', 1)[0]
        kinds[kind] = kinds.get(kind, 0) + 1
    print(f"{args.name}: {len(lines)} operations, {os.path.getsize(path) // 1024} KB:", " ".join(f"{k} {v}" for k, v in sorted(kinds.items())))


def play_once(args):
    page = "file://" + os.path.join(RECORDINGS, args.name + ".html")
    with tempfile.TemporaryFile("w+") as output:
        process = subprocess.Popen([args.binary, page], env=environment(), stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
        deadline = time.time() + args.timeout
        found = None
        while found is None and time.time() < deadline and process.poll() is None:
            time.sleep(0.2)
            output.seek(0)
            found = next((line for line in output.read().split("\n") if "REPLAY total" in line), None)
        stop(process)
    return found[found.index("REPLAY"):] if found else None


def play(args):
    totals = []
    for _ in range(args.runs):
        line = play_once(args)
        print(line or "no result (the page did not finish in time)")
        if line:
            totals.append(float(line.split()[2]))
    if len(totals) > 1:
        print(f"{args.name}: median {statistics.median(totals):.0f} ms, spread {min(totals):.0f}-{max(totals):.0f}")
    return 0 if totals else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("record")
    one.add_argument("name")
    one.add_argument("url")
    one.add_argument("--seconds", type=float, default=18)
    two = commands.add_parser("play")
    two.add_argument("name")
    two.add_argument("--runs", type=int, default=3)
    two.add_argument("--timeout", type=float, default=120)
    for command in (one, two):
        command.add_argument("--binary", default="./solar")
    args = parser.parse_args()
    return record(args) if args.command == "record" else play(args)


if __name__ == "__main__":
    sys.exit(main())
