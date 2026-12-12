#!/usr/bin/env python3
"""Headless measurements of the engine without the window: pages like a video site's (thousands of rules and elements, ids used
more than once) and a long article, run by build/WptTest. Prints each step's time (the pages' own BENCH lines), and the
process's user time and peak resident memory.

  python3 tools/perfheadless.py [--bin build/WptTest] [--runs 3] [page ...]
"""
import argparse, os, re, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--bin", default="build/WptTest")
ap.add_argument("--runs", type=int, default=1)
ap.add_argument("pages", nargs="*", default=["yt-light", "yt-heavy", "static-doc"])
args = ap.parse_args()
out = "build/perfbench"
subprocess.run([sys.executable, "tests/perf/headless/genpages.py", out], check=True, stdout=subprocess.DEVNULL)
for page in args.pages:
    for run in range(args.runs):
        started = time.time()
        # (wait4: the peak memory of this child alone, not the largest of all the children so far.)
        proc = subprocess.Popen([args.bin, f"{out}/{page}.html"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        text = proc.stdout.read()
        _, _, usage = os.wait4(proc.pid, 0)
        proc.returncode = 0
        wall = time.time() - started
        print(f"== {page} (run {run + 1}): user {usage.ru_utime:.2f}s, wall {wall:.2f}s, peak RSS {usage.ru_maxrss // 1024} MB")
        for line in text.splitlines():
            m = re.match(r".*BENCH (.*) ([0-9.]+)$", line)
            if m:
                print(f"   {m.group(1):70s} {float(m.group(2)):8.1f} ms")
