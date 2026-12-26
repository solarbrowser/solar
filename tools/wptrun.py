#!/usr/bin/env python3
"""Runs WPT pages in parallel and writes one line per page: path, exit code, passed/total, the first failure.

usage: tools/wptrun.py OUTPUT DIR...   (runs every .html page below tests/wpt/DIR that is not a support file)
       tools/wptrun.py --check LIST...  (runs the pages the file lists, each in a process of its own, and fails if one fails)
"""
import os
import re
import json
import subprocess
import sys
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


def run_page(path):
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
