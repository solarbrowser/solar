#!/usr/bin/env python3
"""Runs WPT pages in parallel and writes one line per page: path, exit code, passed/total, the first failure.

usage: tools/wptrun.py OUTPUT DIR...   (runs every .html page below tests/wpt/DIR that is not a support file)
       tools/wptrun.py --check LIST...  (runs the pages the file lists, each in a process of its own, and fails if one fails)
"""
import os
import re
import json
import select
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

SKIP = re.compile(r"/resources/|/support/|-support|-ref\.html|-frame|-iframe|\.part\.html|-subframe|/tmp/")


TIMES = "build/wpt-times.json"


def run(path):
    started = time.time()
    line = run_page(path)
    TIMING[path] = time.time() - started
    return line


TIMING = {}


# Each worker sends its pages to a server of its own (WptTest with WPT_SERVE, see Serve there), which runs each in a process forked from one that made the
# browser's own scripts and a page's window ready once, rather than starting a process for it. What the page does is still its own process's; its output and
# exit status come back as a run of its own gives them. The default for the runner's own WptTest; WPT_SERVE=0 starts a process for each page, and WPT_SERVE=1
# serves with another binary (WPT_BIN) as well.
SERVERS = threading.local()
SERVE = os.environ.get("WPT_SERVE") == "1" or ("WPT_SERVE" not in os.environ and "WPT_BIN" not in os.environ)


def served(path):
    server = getattr(SERVERS, "server", None)
    if server is None or server.poll() is not None:
        server = subprocess.Popen(["bash", "-c", f"ulimit -v 4000000; exec ./build/{os.environ.get('WPT_BIN', 'WptTest')}"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, env={**os.environ, "WPT_SERVE": "1"})
        SERVERS.server = server
    try:
        server.stdin.write((path + "\n").encode())
        server.stdin.flush()
    except OSError:
        SERVERS.server = None
        return None
    out = bytearray()
    deadline = time.time() + 90
    while True:
        left = deadline - time.time()
        if left <= 0:
            server.kill()
            SERVERS.server = None
            return "", 124
        ready, _, _ = select.select([server.stdout], [], [], left)
        if not ready:
            continue
        chunk = os.read(server.stdout.fileno(), 65536)
        if not chunk:  # (the server is gone: the page is run by itself instead)
            SERVERS.server = None
            return None
        out += chunk
        done = re.search(rb"\n@@wpt-done (\d+)@@\n", out)
        if done:
            return out[:done.start()].decode(errors="replace"), int(done[1])


def run_page(path):
    result = served(path) if SERVE else None
    if result is not None:
        text, code = result
        if code == 124 and not text:
            return f"{path} :: rc=124 NO SUMMARY"
    else:
        try:
            out = subprocess.run(["bash", "-c", f"ulimit -v 4000000; timeout 60 ./build/{os.environ.get('WPT_BIN', 'WptTest')} {path}"], capture_output=True, text=True, errors="replace", timeout=90)
            text = out.stdout + out.stderr
            code = out.returncode
        except subprocess.TimeoutExpired:
            return f"{path} :: rc=124 NO SUMMARY"
    summary = re.findall(r"^(\d+)/(\d+) passed", text, re.M)
    first = next((l.strip() for l in text.splitlines() if l.strip().startswith("FAIL")), "")
    s = f"{summary[-1][0]}/{summary[-1][1]} passed" if summary else "NO SUMMARY"
    verify = next((l.strip() for l in text.splitlines() if l.startswith("VERIFY")), "")
    return f"{path} :: rc={code} {s}" + (f" | {first[:200]}" if first else "") + (f" | {verify[:300]}" if verify else "")


def check(listings):
    pages = []
    for listing in listings:
        pages += [l.strip() for l in open(listing) if l.strip()]
    # The slowest pages of the last run go first, so that none is left running alone at the end.
    try:
        known = json.load(open(TIMES))
    except (OSError, ValueError):
        known = {}
    pages.sort(key=lambda p: -known.get(p, 1.0))
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        lines = list(pool.map(run, pages))
    try:
        known.update(TIMING)
        os.makedirs(os.path.dirname(TIMES), exist_ok=True)
        json.dump(known, open(TIMES, "w"))
    except OSError:
        pass
    for l in lines:
        if "VERIFY" in l:
            print(l)
    # (Every page's line, for comparing two runs: WPT_LINES=file.)
    if os.environ.get("WPT_LINES"):
        with open(os.environ["WPT_LINES"], "w") as out:
            out.write("\n".join(lines) + "\n")
    failed = [l for l in lines if not re.search(r"rc=0 (\d+)/\1 passed", l)]
    for l in failed:
        print(l)
    print(f"wpt pages: {len(pages) - len(failed)} of {len(pages)} passed")
    sys.exit(1 if failed else 0)


def main():
    if sys.argv[1] == "--check":
        check(sys.argv[2:])
    output, dirs = sys.argv[1], sys.argv[2:]
    pages = []
    for d in dirs:
        for root, _, files in os.walk(f"tests/wpt/{d}"):
            for f in files:
                p = os.path.join(root, f)
                if (f.endswith((".html", ".htm", ".xhtml", ".svg")) or ((f.endswith(".any.js") or f.endswith(".window.js")) and f != "idlharness.any.js" and (os.environ.get("WPT_ANY_ALL") or any(x in p for x in ("/console/", "/webmessaging/", "/structured-clone/", "/safe-passing-of-structured-data/", "/css/"))))) and not SKIP.search(p):
                    pages.append(p)
    pages.sort()
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        lines = list(pool.map(run, pages))
    with open(output, "w") as out:
        out.write("\n".join(lines) + "\n")
    ok = sum(1 for l in lines if re.search(r"rc=0 (\d+)/\1 passed", l) and not re.search(r"rc=0 0/0", l))
    print(f"{len(pages)} pages, {ok} pass whole; written to {output}")


main()
