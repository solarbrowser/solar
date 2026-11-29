#!/usr/bin/env python3
"""Opens a list of real sites in Solar, without a window, and writes down what went wrong: what the console said, what failed to load, what crashed or did not end, how long it took and
where the time went, and whether the page was left blank. The errors are grouped by what they say, and the ones that say something is missing (X is not a function, Y is not defined) are
counted over the sites: that list is what the engine lacks most often.

It is a tool for priorities and for seeing a change over time, not for exactness: advertisements, consent banners, bot walls and regions make a run differ from another.

usage: tools/sitecrawl.py run [--sites FILE] [--out DIR] [--only TEXT] [--limit N] [--jobs N] [--timeout S] [--settle MS] [--solar PATH]
       tools/sitecrawl.py report DIR            the summary again, from what a run wrote
       tools/sitecrawl.py compare OLD_DIR NEW_DIR   what changed between two runs
       tools/sitecrawl.py perf [--sites FILE] [--out DIR] [--only TEXT] [--limit N] [--jobs N] [--seconds S]
                                         speed (Linux: perf, systemd-run, chromium): each site is watched for S seconds in Solar and in Chromium; processor time, when each fell quiet,
                                         memory, and where the page process of Solar spent it. Writes DIR/perf.json and DIR/perf.md (build/crawl/perf-<date>).
       tools/sitecrawl.py perf-report DIR    the speed summary again

A run writes DIR/results.json, DIR/summary.md, DIR/logs/NAME.log and DIR/shots/NAME.png (build/crawl/<date> if there is no --out).
"""
import argparse
import collections
import concurrent.futures
import datetime
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import urllib.parse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Lines that the program writes about itself (timings, and what it is doing): they are not what the page said.
DIAGNOSTIC = re.compile(
    r"^(\s*(fetch\s|waited |document |early frame|after load|step changed|version:|frame:|LoadPage|loading |loaded in|window:|vsync:|gpu:|history|\[\d+ ms\]|SDL|solar:|Fontconfig|libpng))"
    r"|^\s*$")
LOADED = re.compile(r"^loaded in (\d+) ms")
PAGE_TIME = re.compile(r"LoadPage took (\d+) ms \((\d+) ms of it waiting; scripts (\d+) ms, style sheets parsed (\d+) ms, layout (\d+) ms\)")
# What says that something went wrong.
ERROR = re.compile(
    r"(Uncaught|\b\w*Error\b|is not a function|is not defined|is not a constructor|Cannot read propert|cannot read propert|not implemented|Unsupported|unsupported|failed|Failed|cannot |Cannot |"
    r"^\s*\[[45]\d\d\]|sandbox:|panic|assert|Segmentation|terminate called|AddressSanitizer|stack overflow|out of memory)")
# What says that the engine lacks something.
MISSING = [
    (re.compile(r"([\w$.\[\]'\"]+) is not a function"), "not a function"),
    (re.compile(r"([\w$.]+) is not a constructor"), "not a constructor"),
    (re.compile(r"([\w$]+) is not defined"), "not defined"),
    (re.compile(r"Cannot read propert(?:y|ies) of (?:undefined|null)(?: \(reading '([^']*)'\))?"), "read of undefined"),
    (re.compile(r"([\w$.]+) (?:is )?not (?:supported|implemented)"), "not implemented"),
]


def name_of(url):
    parts = urllib.parse.urlparse(url)
    text = (parts.netloc + parts.path + ("_" + parts.query if parts.query else "")).strip("/")
    return re.sub(r"[^A-Za-z0-9._-]+", "_", text)[:90]


def read_sites(path):
    sites = []
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t")
        sites.append({"url": fields[0], "kind": fields[1] if len(fields) > 1 else ""})
    return sites


def signature(line):
    """What a line says, with what differs from one site to another taken out, so that the same complaint of two sites is one."""
    text = line.strip()
    text = re.sub(r"https?://\S+", "URL", text)
    text = re.sub(r"\b[0-9a-f]{8,}\b", "HEX", text)
    text = re.sub(r"\d+(\.\d+)?", "N", text)
    text = re.sub(r"\s+", " ", text)
    return text[:140]


def blank_ratio(path):
    """The part of the picture that is of its commonest colour, or None where Pillow is not there."""
    try:
        from PIL import Image
    except ImportError:
        return None
    try:
        image = Image.open(path).convert("RGB")
    except Exception:
        return None
    image.thumbnail((160, 100))
    colours = image.getcolors(maxcolors=image.width * image.height + 1) or []
    if not colours:
        return None
    return max(count for count, _ in colours) / float(image.width * image.height)


def run_one(site, args, out):
    url = site["url"]
    name = name_of(url)
    log_path = os.path.join(out, "logs", name + ".log")
    shot_path = os.path.join(out, "shots", name + ".png")
    env = dict(os.environ)
    env.update({
        "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "SOLAR_GUI_TIMES": "1", "SOLAR_GUI_SHOT": shot_path, "SOLAR_GUI_SETTLE": str(args.settle),
        "SOLAR_SETTINGS_FILE": os.path.join(out, "settings.conf"),
    })
    started = time.time()
    status = "ok"
    with open(log_path, "w", encoding="utf-8", errors="replace") as log:
        # (A group of its own: the browser starts processes, and all of them are to end when the time is up.)
        process = subprocess.Popen([args.solar, url], stdout=log, stderr=subprocess.STDOUT, env=env, cwd=ROOT, start_new_session=True)
        try:
            code = process.wait(timeout=args.timeout)
        except subprocess.TimeoutExpired:
            status = "timeout"
            code = None
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
    elapsed = time.time() - started
    text = open(log_path, encoding="utf-8", errors="replace").read()
    loaded = [int(m.group(1)) for line in text.splitlines() for m in [LOADED.match(line)] if m]
    times = [tuple(int(x) for x in m.groups()) for m in PAGE_TIME.finditer(text)]
    slowest = max(times, key=lambda t: t[0]) if times else None
    console = [line for line in text.splitlines() if not DIAGNOSTIC.match(line)]
    errors = [line for line in console if ERROR.search(line)]
    if code not in (0, None) and status == "ok":
        status = "crash" if code < 0 or code >= 128 or re.search(r"Segmentation|terminate called|AddressSanitizer|sandbox: system call", text) else "exit %d" % code
    if not os.path.exists(shot_path) and status == "ok":
        status = "no picture"
    blank = blank_ratio(shot_path) if os.path.exists(shot_path) else None
    if status == "ok" and blank is not None and blank > 0.985:
        status = "blank"
    record = {
        "url": url, "kind": site["kind"], "name": name, "status": status, "exit": code, "seconds": round(elapsed, 1),
        # (The program says "loaded in" twice for a page that has scripts: when its document is there, and when it has all it asked for. The last is the one that matters.)
        "loaded_ms": loaded[-1] if loaded else None,
        "page_ms": slowest[0] if slowest else None, "waiting_ms": slowest[1] if slowest else None, "scripts_ms": slowest[2] if slowest else None,
        "styles_ms": slowest[3] if slowest else None, "layout_ms": slowest[4] if slowest else None,
        "blank": round(blank, 3) if blank is not None else None,
        "console": len(console), "errors": [line.strip()[:300] for line in errors[:60]],
    }
    return record


def missing_of(line):
    for pattern, kind in MISSING:
        found = pattern.search(line)
        if found:
            return kind, (found.group(1) if found.groups() and found.group(1) else "")
    return None


def summarise(results, out):
    lines = []
    total = len(results)
    by_status = collections.Counter(r["status"] for r in results)
    lines.append("# Crawl of %d sites\n" % total)
    lines.append("Status: " + ", ".join("%s %d" % (k, v) for k, v in sorted(by_status.items(), key=lambda kv: -kv[1])) + "\n")
    loaded = sorted(r["loaded_ms"] for r in results if r["loaded_ms"] is not None)
    if loaded:
        lines.append("Time to load (the sites that did): median %d ms, 90th percentile %d ms, slowest %d ms.\n" % (loaded[len(loaded) // 2], loaded[int(len(loaded) * 0.9)], loaded[-1]))

    # What the errors say, over the sites.
    sites_of = collections.defaultdict(set)
    count_of = collections.Counter()
    example = {}
    missing_sites = collections.defaultdict(set)
    for r in results:
        for line in r["errors"]:
            sig = signature(line)
            sites_of[sig].add(r["url"])
            count_of[sig] += 1
            example.setdefault(sig, line)
            miss = missing_of(line)
            if miss:
                missing_sites[miss].add(r["url"])
    lines.append("\n## What is missing most often (over sites)\n")
    lines.append("| Sites | What | Kind |\n|---:|---|---|")
    for (kind, what), sites in sorted(missing_sites.items(), key=lambda kv: -len(kv[1]))[:40]:
        lines.append("| %d | `%s` | %s |" % (len(sites), what or "(a read of undefined)", kind))
    lines.append("\n## The errors that come most often (over sites)\n")
    lines.append("| Sites | Times | Error |\n|---:|---:|---|")
    for sig, sites in sorted(sites_of.items(), key=lambda kv: (-len(kv[1]), -count_of[kv[0]]))[:40]:
        lines.append("| %d | %d | `%s` |" % (len(sites), count_of[sig], example[sig].strip()[:130].replace("|", "\\|")))

    lines.append("\n## Sites that did not work\n")
    bad = [r for r in results if r["status"] != "ok"]
    if not bad:
        lines.append("None.\n")
    for r in sorted(bad, key=lambda r: r["status"]):
        lines.append("* **%s** %s (%s): `logs/%s.log`" % (r["status"], r["url"], r["kind"], r["name"]))

    lines.append("\n## The slowest (where the time went, in ms)\n")
    lines.append("| Site | Loaded | Page | Waiting | Scripts | Styles | Layout |\n|---|---:|---:|---:|---:|---:|---:|")
    for r in sorted([r for r in results if r["loaded_ms"] is not None], key=lambda r: -r["loaded_ms"])[:20]:
        lines.append("| %s | %s | %s | %s | %s | %s | %s |" % (r["url"], r["loaded_ms"], r["page_ms"], r["waiting_ms"], r["scripts_ms"], r["styles_ms"], r["layout_ms"]))

    lines.append("\n## All\n")
    lines.append("| Site | Kind | Status | Loaded ms | Errors | Blank |\n|---|---|---|---:|---:|---:|")
    for r in results:
        lines.append("| %s | %s | %s | %s | %d | %s |" % (r["url"], r["kind"], r["status"], r["loaded_ms"] if r["loaded_ms"] is not None else "", len(r["errors"]), r["blank"] if r["blank"] is not None else ""))
    text = "\n".join(lines) + "\n"
    with open(os.path.join(out, "summary.md"), "w", encoding="utf-8") as f:
        f.write(text)
    return text


def command_run(args):
    sites = read_sites(args.sites)
    if args.only:
        sites = [s for s in sites if args.only in s["url"] or args.only == s["kind"]]
    if args.limit:
        sites = sites[: args.limit]
    out = args.out or os.path.join(ROOT, "build", "crawl", datetime.datetime.now().strftime("%Y-%m-%d-%H%M"))
    os.makedirs(os.path.join(out, "logs"), exist_ok=True)
    os.makedirs(os.path.join(out, "shots"), exist_ok=True)
    with open(os.path.join(out, "settings.conf"), "w") as f:
        f.write("tabs=top\ntheme=light\n")
    print("%d sites, %d at a time, %s" % (len(sites), args.jobs, out))
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {pool.submit(run_one, s, args, out): s for s in sites}
        for future in concurrent.futures.as_completed(futures):
            r = future.result()
            results.append(r)
            print("%3d/%d %-10s %6s ms  %2d errors  %s" % (len(results), len(sites), r["status"], r["loaded_ms"] if r["loaded_ms"] is not None else "-", len(r["errors"]), r["url"]), flush=True)
    order = {s["url"]: i for i, s in enumerate(sites)}
    results.sort(key=lambda r: order[r["url"]])
    with open(os.path.join(out, "results.json"), "w", encoding="utf-8") as f:
        json.dump(results, f, indent=1)
    summarise(results, out)
    print("\nwritten: %s/summary.md" % out)


def command_report(args):
    results = json.load(open(os.path.join(args.dir, "results.json"), encoding="utf-8"))
    print(summarise(results, args.dir))


def command_compare(args):
    old = {r["url"]: r for r in json.load(open(os.path.join(args.old, "results.json"), encoding="utf-8"))}
    new = {r["url"]: r for r in json.load(open(os.path.join(args.new, "results.json"), encoding="utf-8"))}
    print("# %s -> %s\n" % (args.old, args.new))
    fixed = [u for u in new if u in old and old[u]["status"] != "ok" and new[u]["status"] == "ok"]
    broke = [u for u in new if u in old and old[u]["status"] == "ok" and new[u]["status"] != "ok"]
    print("Now work: %d" % len(fixed))
    for u in fixed:
        print("  + %s (was %s)" % (u, old[u]["status"]))
    print("No longer work: %d" % len(broke))
    for u in broke:
        print("  - %s (now %s)" % (u, new[u]["status"]))
    faster, slower = [], []
    for u in new:
        # (A site that did not finish has only the time its document took: it is not compared.)
        if u in old and old[u]["status"] == "ok" and new[u]["status"] == "ok" and old[u]["loaded_ms"] and new[u]["loaded_ms"]:
            ratio = new[u]["loaded_ms"] / old[u]["loaded_ms"]
            (faster if ratio < 0.8 else slower if ratio > 1.25 else []).append((ratio, u, old[u]["loaded_ms"], new[u]["loaded_ms"]))
    print("Faster by a fifth or more: %d" % len(faster))
    for ratio, u, a, b in sorted(faster)[:15]:
        print("  %s %d -> %d ms" % (u, a, b))
    print("Slower by a quarter or more: %d" % len(slower))
    for ratio, u, a, b in sorted(slower, reverse=True)[:15]:
        print("  %s %d -> %d ms" % (u, a, b))
    old_sigs = {signature(l) for r in old.values() for l in r["errors"]}
    new_sigs = {signature(l) for r in new.values() for l in r["errors"]}
    print("Errors that are new: %d, gone: %d" % (len(new_sigs - old_sigs), len(old_sigs - new_sigs)))
    for sig in sorted(new_sigs - old_sigs)[:15]:
        print("  new: " + sig)


# ---- Speed: where the time goes, and how that compares with Chromium ----

# What the samples of a page's process are counted under, by what the function is of; the first that matches.
BUCKETS = [
    ("style", r"solar::css"),
    ("layout", r"solar::layout"),
    ("paint", r"solar::paint|solar::gui::(Gpu|List|Frame)|\bSk[A-Z_a-z0-9]*::|\bsk_|skgpu|skvx|portable::|hsw::|skx::|ml3"),
    ("js gc", r"Quanta::.*(Mark|Collector|Heap|Sweep|scan_range|Visitor|::trace)"),
    ("js compile", r"Quanta::.*(Lexer|Parser|BytecodeCompiler|collect_)|Quanta::VM::jit::(opt::)?(Emitter|Builder|Compiler|Assembler)"),
    ("js run", r"Quanta::|\[JIT\]"),
    ("dom/html/web", r"solar::(dom|html|web|webapi)"),
    ("network", r"solar::net|SSL_|EVP_|nghttp2|inflate|Brotli|ZSTD_"),
    ("text", r"hb_|OT::|AAT::|FT_|solar::font|solar::text"),
    ("memory", r"\bmi_|_mi_|malloc|\bfree\b|memmove|memcpy|memset|operator new|operator delete"),
    ("clock reads", r"clock_gettime"),
]
PERF_LINE = re.compile(r"^\s*[\d.]+%\s+(\d+)\s+(\d+):\S*\s+(\S+)\s+\[[.k]\]\s+(.*)$")


def bucket_of(dso, symbol):
    if "[JIT]" in dso:
        return "js run"
    # (The C library's copying and filling routines are not named in its symbols.)
    if dso.startswith("libc.so") and symbol.startswith("0x"):
        return "memory"
    for name, pattern in BUCKETS:
        if re.search(pattern, symbol):
            return name
    return "other"


def cgroup_of(pid):
    try:
        with open("/proc/%d/cgroup" % pid) as f:
            return "/sys/fs/cgroup" + f.read().strip().split("::", 1)[1]
    except (OSError, IndexError):
        return None


def read_number(path, key=None):
    try:
        with open(path) as f:
            for line in f:
                if key is None:
                    return int(line)
                if line.startswith(key + " "):
                    return int(line.split()[1])
    except (OSError, ValueError):
        pass
    return None


def observed(command, env, log_path, seconds, unit):
    """Runs the command in a group of processes of its own for `seconds`, and gives the processor time all of them used, when they fell quiet, and the most memory they held."""
    wrapped = ["systemd-run", "--user", "--scope", "-q", "--unit=" + unit, "-p", "MemoryMax=4G"] + command
    samples, peak, group = [], 0, None
    with open(log_path, "w", encoding="utf-8", errors="replace") as log:
        process = subprocess.Popen(wrapped, stdout=log, stderr=subprocess.STDOUT, env=env, cwd=ROOT, start_new_session=True)
        started = time.monotonic()
        while process.poll() is None and time.monotonic() - started < seconds:
            time.sleep(0.5)
            if not group or not group.endswith(".scope"):
                group = cgroup_of(process.pid)
            if not group or not group.endswith(".scope"):
                continue
            used = read_number(group + "/cpu.stat", "usage_usec")
            if used is not None:
                samples.append((time.monotonic() - started, used / 1e6))
            peak = max(peak, read_number(group + "/memory.peak") or 0)
        # (A program that ends by itself is given a moment past its time; then it is interrupted, so that what records it can finish its file.)
        try:
            process.wait(timeout=15)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGINT)
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait()
    subprocess.run(["systemctl", "--user", "stop", unit + ".scope"], capture_output=True)
    samples = [s for s in samples if s[0] <= seconds]
    if not samples:
        return {"cpu_s": None, "quiet_s": None, "idle_cores": None, "peak_mb": None}
    # How busy each half second was, in processors.
    busy = [(t1, (u1 - u0) / max(t1 - t0, 1e-3)) for (t0, u0), (t1, u1) in zip([(0.0, 0.0)] + samples, samples)]
    loud = [t for t, cores in busy if cores > 0.25]
    last = samples[-1][0]
    tail = [s for s in samples if s[0] >= last - 5]
    idle = (tail[-1][1] - tail[0][1]) / max(tail[-1][0] - tail[0][0], 1e-3) if len(tail) > 1 else None
    return {
        "cpu_s": round(samples[-1][1], 2),
        "quiet_s": None if loud and loud[-1] > last - 2 else round(loud[-1] if loud else 0.0, 1),  # None: it never fell quiet
        "idle_cores": round(idle, 2) if idle is not None else None,
        "peak_mb": round(peak / 1048576) if peak else None,
    }


def solar_run(url, args, out, name, record_perf):
    state = tempfile.mkdtemp(prefix="solar-perf-")
    env = dict(os.environ)
    shot = os.path.join(out, "shots", name + ".bmp")
    env.update({"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "SOLAR_GUI_CPU": "1", "SOLAR_IDB_DIR": state,
                "SOLAR_SETTINGS_FILE": os.path.join(out, "settings.conf"),
                "SOLAR_BROWSER_SCRIPT": "wait:%d;shot:%s;quit" % (args.seconds * 1000, shot)})
    command = [args.solar, url]
    if record_perf:
        command = ["perf", "record", "-e", "cycles:u", "-F", "499", "-m", "16", "-o", os.path.join(out, "perf", name + ".data"), "--"] + command
    log_path = os.path.join(out, "logs", name + ".solar.log")
    result = observed(command, env, log_path, args.seconds, "solarperf-%d-%s" % (os.getpid(), hashlib.sha1((name + str(record_perf)).encode()).hexdigest()[:10]))
    text = open(log_path, encoding="utf-8", errors="replace").read()
    loaded = [int(m.group(1)) for line in text.splitlines() for m in [LOADED.match(line)] if m]
    result["loaded_ms"] = loaded[-1] if loaded else None
    result["blank"] = blank_ratio(shot) if os.path.exists(shot) else None
    result["status"] = "no picture" if not os.path.exists(shot) else "blank" if (result["blank"] or 0) > 0.985 else "ok"
    shutil.rmtree(state, ignore_errors=True)
    return result


def chromium_run(url, args, out, name):
    state = tempfile.mkdtemp(prefix="chromium-perf-")
    # (The same size, drawing on the processor as Solar does here, and not saying it is a headless one: sites answer that with other pages.)
    # (Without the session bus: Chromium moves its first process to a group of its own through it, out of the one that is measured.)
    command = ["env", "DBUS_SESSION_BUS_ADDRESS=disabled:", args.chromium, "--headless=new", "--disable-gpu", "--no-first-run", "--user-data-dir=" + state, "--window-size=1280,800", "--remote-debugging-port=0",
               "--user-agent=Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36", url]
    result = observed(command, dict(os.environ), os.path.join(out, "logs", name + ".chromium.log"), args.seconds,
                      "chromeperf-%d-%s" % (os.getpid(), hashlib.sha1(name.encode()).hexdigest()[:10]))
    shutil.rmtree(state, ignore_errors=True)
    return result


def buckets_of(data_path):
    """The shares of the page process's samples (the process with the most of them in style, layout and script)."""
    if not os.path.exists(data_path) or os.path.getsize(data_path) == 0:
        return None
    report = subprocess.run(["perf", "report", "-i", data_path, "--stdio", "-n", "--no-children", "--sort", "pid,dso,sym", "--percent-limit", "0.02"],
                            capture_output=True, text=True, errors="replace").stdout
    by_process = collections.defaultdict(collections.Counter)
    for line in report.splitlines():
        m = PERF_LINE.match(line)
        if m:
            by_process[m.group(2)][bucket_of(m.group(3), m.group(4))] += int(m.group(1))
    if not by_process:
        return None
    engine = ("style", "layout", "js run", "js compile", "js gc")
    page = max(by_process.values(), key=lambda c: sum(c[k] for k in engine))
    total = sum(page.values())
    return {name: round(count * 100.0 / total, 1) for name, count in page.most_common()}


def perf_one(site, args, out):
    url, name = site["url"], name_of(site["url"])
    return {"url": url, "kind": site["kind"], "name": name, "solar": solar_run(url, args, out, name, True), "chromium": chromium_run(url, args, out, name)}


def less(value, base):
    return None if value is None else max(value - base, 0.0)


def perf_summary(data, out):
    results, base = data["results"], data["blank"]
    rows = []
    for r in results:
        s, c = r["solar"], r["chromium"]
        # (What each takes to be there with an empty page is taken off: it is the cost of the site that is compared. A floor keeps a tiny page from giving a huge ratio.)
        sc, cc = less(s["cpu_s"], base["solar"]["cpu_s"] or 0), less(c["cpu_s"], base["chromium"]["cpu_s"] or 0)
        ratio = None if sc is None or cc is None else (sc + 0.3) / (cc + 0.3)
        rows.append((r, sc, cc, ratio))
    comparable = [row for row in rows if row[0]["solar"]["status"] == "ok" and row[3] is not None]
    lines = ["# Speed of %d sites (%d s watched each)\n" % (len(results), data["seconds"])]
    if comparable:
        ratios = sorted(row[3] for row in comparable)
        lines.append("Processor time against Chromium (%d sites that drew a page): median %.1f times, 90th percentile %.1f times.\n" % (len(ratios), ratios[len(ratios) // 2], ratios[int(len(ratios) * 0.9)]))
    restless = [row for row in comparable if row[0]["solar"]["quiet_s"] is None]
    lines.append("Never fell quiet: %d in Solar, %d in Chromium.\n" % (len(restless), sum(1 for row in comparable if row[0]["chromium"]["quiet_s"] is None)))

    totals, counted = collections.Counter(), 0
    for r, sc, cc, ratio in comparable:
        if r.get("buckets") and sc:
            counted += 1
            for name, share in r["buckets"].items():
                totals[name] += share * sc / 100.0  # (weighted by the processor time of the site)
    if totals:
        lines.append("\n## Where the page process's time goes (%d sites, weighted by processor time)\n\n| Part | Share | Seconds |\n|---|---:|---:|" % counted)
        for name, secs in totals.most_common():
            lines.append("| %s | %.1f%% | %.0f |" % (name, secs * 100.0 / sum(totals.values()), secs))

    def table(title, chosen):
        lines.append("\n## %s\n\n| Site | Solar CPU s | Chromium CPU s | Times | Quiet s (Solar / Chromium) | Peak MB (S / C) | Top parts |\n|---|---:|---:|---:|---|---|---|" % title)
        for r, sc, cc, ratio in chosen:
            s, c = r["solar"], r["chromium"]
            parts = ", ".join("%s %d%%" % (k, v) for k, v in list((r.get("buckets") or {}).items())[:3])
            quiet = lambda v: "never" if v is None else v
            lines.append("| %s | %s | %s | %s | %s / %s | %s / %s | %s |" % (r["url"], "" if sc is None else "%.1f" % sc, "" if cc is None else "%.1f" % cc,
                                                                            "" if ratio is None else "%.1f" % ratio, quiet(s["quiet_s"]), quiet(c["quiet_s"]), s["peak_mb"], c["peak_mb"], parts))

    table("Worst against Chromium", sorted(comparable, key=lambda row: -row[3])[:25])
    table("Most processor time in Solar", sorted(comparable, key=lambda row: -(row[1] or 0))[:20])
    table("Never quiet in Solar", restless)
    table("Not compared (Solar drew no page)", [row for row in rows if row[0]["solar"]["status"] != "ok"])
    text = "\n".join(lines) + "\n"
    with open(os.path.join(out, "perf.md"), "w", encoding="utf-8") as f:
        f.write(text)
    return text


def command_perf(args):
    sites = read_sites(args.sites)
    if args.only:
        sites = [s for s in sites if args.only in s["url"] or args.only == s["kind"]]
    if args.limit:
        sites = sites[: args.limit]
    out = args.out or os.path.join(ROOT, "build", "crawl", "perf-" + datetime.datetime.now().strftime("%Y-%m-%d-%H%M"))
    for part in ("logs", "shots", "perf"):
        os.makedirs(os.path.join(out, part), exist_ok=True)
    with open(os.path.join(out, "settings.conf"), "w") as f:
        f.write("tabs=top\ntheme=light\n")
    print("%d sites, %d at a time, %s" % (len(sites), args.jobs, out), flush=True)
    blank = {"solar": solar_run("about:blank", args, out, "blank", False), "chromium": chromium_run("about:blank", args, out, "blank")}
    print("empty page: solar %s s, chromium %s s" % (blank["solar"]["cpu_s"], blank["chromium"]["cpu_s"]), flush=True)
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(perf_one, s, args, out) for s in sites]
        for future in concurrent.futures.as_completed(futures):
            r = future.result()
            results.append(r)
            print("%3d/%d %-10s solar %5s s  chromium %5s s  %s" % (len(results), len(sites), r["solar"]["status"], r["solar"]["cpu_s"], r["chromium"]["cpu_s"], r["url"]), flush=True)
    order = {s["url"]: i for i, s in enumerate(sites)}
    results.sort(key=lambda r: order[r["url"]])
    # (Read afterwards: reading a recording takes processor time that the sites still being watched would lose.)
    print("reading the recordings", flush=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        for r, buckets in zip(results, pool.map(lambda r: buckets_of(os.path.join(out, "perf", r["name"] + ".data")), results)):
            r["buckets"] = buckets
    data = {"seconds": args.seconds, "blank": blank, "results": results}
    with open(os.path.join(out, "perf.json"), "w", encoding="utf-8") as f:
        json.dump(data, f, indent=1)
    perf_summary(data, out)
    print("written: %s/perf.md" % out)


def command_perf_report(args):
    print(perf_summary(json.load(open(os.path.join(args.dir, "perf.json"), encoding="utf-8")), args.dir))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    run = sub.add_parser("run")
    run.add_argument("--sites", default=os.path.join(ROOT, "tools", "crawl", "sites.txt"))
    run.add_argument("--out")
    run.add_argument("--only", help="a part of an address, or a kind (news, dev, probe-video ...)")
    run.add_argument("--limit", type=int)
    run.add_argument("--jobs", type=int, default=3)
    run.add_argument("--timeout", type=int, default=90, help="seconds before a site is given up")
    run.add_argument("--settle", type=int, default=10000, help="ms the program waits before it takes the picture")
    run.add_argument("--solar", default=os.path.join(ROOT, "solar"))
    report = sub.add_parser("report")
    report.add_argument("dir")
    compare = sub.add_parser("compare")
    compare.add_argument("old")
    compare.add_argument("new")
    perf = sub.add_parser("perf")
    perf.add_argument("--sites", default=os.path.join(ROOT, "tools", "crawl", "sites.txt"))
    perf.add_argument("--out")
    perf.add_argument("--only", help="a part of an address, or a kind")
    perf.add_argument("--limit", type=int)
    perf.add_argument("--jobs", type=int, default=2)
    perf.add_argument("--seconds", type=int, default=20, help="how long each site is watched")
    perf.add_argument("--solar", default=os.path.join(ROOT, "solar"))
    perf.add_argument("--chromium", default="chromium")
    perf_report = sub.add_parser("perf-report")
    perf_report.add_argument("dir")
    args = parser.parse_args()
    {"run": command_run, "report": command_report, "compare": command_compare, "perf": command_perf, "perf-report": command_perf_report}[args.command](args)


if __name__ == "__main__":
    main()
