#!/usr/bin/env python3
"""Forward one make target to the build.zig step of the same name.

The makefile used to hand Zig whatever was typed. A renamed or mistyped
target therefore produced Zig's own graph error, which says a step doesn't
exist but not what Hanabi calls the work now. This script reads the real
step list from `zig build --help` first, so it can't drift from build.zig:
known targets run exactly as before, and unknown ones stop with the launch
targets people usually want.

The launch targets skip that read. `zig build --help` evaluates the whole
graph, which measured about half a second on a busy Mac -- half a second of
every `make run` and every `make muse`, spent proving a name the makefile
itself spells still exists. Zig still refuses a step it hasn't got, and
`--check` below is what catches a launch name drifting out of build.zig, in
the gates rather than in somebody's launch.
"""

import difflib
import os
import re
import subprocess
import sys

# The names a person types to get a window. `--check` keeps this honest.
LAUNCH = {"run", "run-mock", "run-dev"}


def steps(zig):
    done = subprocess.run([zig, "build", "--help"], capture_output=True, text=True)
    if done.returncode != 0:
        sys.stderr.write(done.stderr or done.stdout)
        raise SystemExit(done.returncode or 2)
    found = []
    in_steps = False
    for line in done.stdout.splitlines():
        if line == "Steps:":
            in_steps = True
            continue
        if not in_steps:
            continue
        match = re.match(r"^  ([A-Za-z0-9_-]+)(?: \(default\))?\s", line)
        if match:
            found.append(match.group(1))
        elif line and not line.startswith(" "):
            break
    if not found:
        print("make: couldn't read the step list from `zig build --help`.", file=sys.stderr)
        raise SystemExit(2)
    return found


def unknown(target, known):
    print(f"make: there's no target named {target!r}.", file=sys.stderr)
    close = difflib.get_close_matches(target, known, n=3, cutoff=0.55)
    if close:
        print("Closest current target{}: {}".format(
            "s" if len(close) > 1 else "", ", ".join(f"make {name}" for name in close)),
            file=sys.stderr)
    print(
        "\nTo launch Hanabi, use `make live` for the configured live socket "
        "backend, `make run` for your usual configured backend, or "
        "`make run-mock` for the offline mock. Renamed targets aren't kept "
        "as aliases. `zig build --help` lists every current step.",
        file=sys.stderr,
    )
    return 2


def main(argv):
    if len(argv) < 3:
        print("usage: make_step.py <zig> <target> [zig flags...]", file=sys.stderr)
        return 2
    zig, target, flags = argv[1], argv[2], argv[3:]
    if target in LAUNCH:
        print(f"make {target} -> {zig} build {target} {' '.join(flags)}".rstrip())
        os.execvp(zig, [zig, "build", target, *flags])
    known = steps(zig)
    if target == "--check":
        # Every name the makefile forwards must be a step Zig really has.
        # The wildcard accepts this list and nothing else, while `live`
        # also has an explicit make rule in front of its step.
        required = {"live", "butterfly", "test", "gate", "core", "client", "ui",
                    "test-core", "test-client", "test-ui"} | LAUNCH
        missing = sorted(required - set(known))
        if missing:
            print(f"make targets missing from build.zig: {', '.join(missing)}", file=sys.stderr)
            return 1
        print(f"make targets: all {len(known)} forwarded names are real build.zig steps")
        return 0
    if target not in known:
        return unknown(target, known)
    print(f"make {target} -> {zig} build {target} {' '.join(flags)}".rstrip())
    os.execvp(zig, [zig, "build", target, *flags])


if __name__ == "__main__":
    sys.exit(main(sys.argv))
