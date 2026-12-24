#!/usr/bin/env python3
"""Run the unit test executables given on the command line, in parallel.

These are 201 independent processes that share nothing: each one that
touches disk makes its own temp directory, and none of them reads what
another wrote. Running them one at a time was 40 s of mostly idle
machine, so they now fill the cores. Output still prints in the order
the executables were named, because interleaved test output is
unreadable and a failure should look the same every run.

The timing tests are the exception. test_perf and
test_background_budget assert CPU ceilings, and a ceiling measured while
fifteen other tests compete for the machine isn't the measurement it
claims to be, so they run alone at the end.
"""

import concurrent.futures
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def run_one(path):
    started = time.monotonic()
    done = subprocess.run([path], cwd=ROOT, capture_output=True, text=True)
    return path, done.returncode, done.stdout + done.stderr, time.monotonic() - started


def main(argv):
    started = time.monotonic()
    timing = {"test_perf", "test_background_budget"}
    parallel = [a for a in argv if Path(a).name not in timing]
    alone = [a for a in argv if Path(a).name in timing]
    jobs = int(os.environ.get("HANABI_UNIT_JOBS", "0") or 0)
    if jobs <= 0:
        jobs = min(os.cpu_count() or 4, 16)
    results = {}
    if parallel:
        with concurrent.futures.ThreadPoolExecutor(
                max_workers=min(jobs, len(parallel))) as pool:
            for path, rc, out, secs in pool.map(run_one, parallel):
                results[path] = (rc, out, secs)
    for path in alone:
        _, rc, out, secs = run_one(path)
        results[path] = (rc, out, secs)
    passed = 0
    for path in argv:
        rc, out, _ = results[path]
        sys.stdout.write(out)
        if rc == 0:
            passed += 1
        else:
            print("%s: FAILED (rc=%s)" % (path, rc))
    failed = len(argv) - passed
    slowest = sorted(results.items(), key=lambda kv: -kv[1][2])[:5]
    print("========================================")
    print("Results: %d/%d passed, %d failed" % (passed, len(argv), failed))
    print("Wall: %.2f s; slowest: %s" % (
        time.monotonic() - started,
        ", ".join("%s %.2fs" % (Path(p).name, s) for p, (_, _, s) in slowest)))
    print("========================================")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
