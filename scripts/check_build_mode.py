#!/usr/bin/env python3
"""Refuse to let a gate measure a binary that isn't the one it means.

    scripts/check_build_mode.py optimized output/hanabi.exe
    scripts/check_build_mode.py sanitized output/hanabi_uitest.exe
    scripts/check_build_mode.py --print output/dev/hanabi.exe

Interactive builds live in output/dev/ and gates read output/, which closes
the ordinary accident. This closes the deliberate ones that end up looking
accidental later: `-Dopt=0` really does install an unoptimised app at the
optimised path, and a binary can be copied over that path by hand. Either
way the gate would otherwise report a regression that is only the compiler
having been told not to bother.

src/build_stamp.cpp stamps "hanabi-build-mode=opt=<n>;sanitize=<0|1>;" into
every app and harness. Reading it from the bytes rather than running
`--version` keeps the check usable on a binary whose launch policy or
sanitizer runtime is the very thing under investigation.

"optimized" means exactly -O2 without sanitizers, because that is what the
baselines were captured against; -O3 is a different program for this purpose
too. "sanitized" requires the sanitizers and lets the level be whatever the
build asked for, since asking for -O2 sanitizer reports is a real request.

--selftest plants each shape in a scratch directory and checks the verdict.
"""
from __future__ import annotations

import pathlib
import re
import sys
import tempfile

STAMP = re.compile(rb"hanabi-build-mode=opt=(\d+);sanitize=([01]);")


def mode_of(path: pathlib.Path):
    found = STAMP.findall(path.read_bytes())
    if not found:
        return None
    modes = {(int(opt), int(san)) for opt, san in found}
    if len(modes) != 1:
        return ("conflicting", sorted(modes))
    return modes.pop()


def describe(mode) -> str:
    if mode is None:
        return "no build-mode stamp at all (built before the stamp existed, or not hanabi)"
    if mode[0] == "conflicting":
        return f"conflicting build-mode stamps {mode[1]}"
    opt, sanitize = mode
    return f"-O{opt}" + (" with sanitizers" if sanitize else "")


def accepts(want: str, mode) -> bool:
    if mode is None or mode[0] == "conflicting":
        return False
    opt, sanitize = mode
    if want == "optimized":
        return opt == 2 and not sanitize
    if want == "sanitized":
        return bool(sanitize)
    raise ValueError(want)


def check(want: str, paths) -> int:
    bad = 0
    for name in paths:
        path = pathlib.Path(name)
        if not path.is_file():
            print(f"check_build_mode: {name} does not exist; build it first "
                  f"('zig build' for the app, 'zig build uitest-build' for the harness)",
                  file=sys.stderr)
            bad = 1
            continue
        mode = mode_of(path)
        if want == "--print":
            print(f"{name}: {describe(mode)}")
            bad = bad or (0 if mode is not None else 1)
        elif not accepts(want, mode):
            print(f"check_build_mode: {name} is {describe(mode)}, and this gate "
                  f"measures the {want} binary. Rebuild without -Dopt "
                  f"('zig build' / 'zig build uitest-build'), or run the gate "
                  f"through scripts/build_sanitized.py if the sanitized "
                  f"binary is the one you mean. The dev app is in output/dev/ "
                  f"and is never what a gate should read.", file=sys.stderr)
            bad = 1
    return bad


def selftest() -> int:
    cases = [
        ("optimized", b"xx hanabi-build-mode=opt=2;sanitize=0; yy", True),
        ("optimized", b"hanabi-build-mode=opt=0;sanitize=0;", False),
        ("optimized", b"hanabi-build-mode=opt=3;sanitize=0;", False),
        ("optimized", b"hanabi-build-mode=opt=1;sanitize=1;", False),
        ("sanitized", b"hanabi-build-mode=opt=1;sanitize=1;", True),
        ("sanitized", b"hanabi-build-mode=opt=2;sanitize=1;", True),
        ("sanitized", b"hanabi-build-mode=opt=2;sanitize=0;", False),
        ("optimized", b"a binary with no stamp", False),
        ("optimized", b"hanabi-build-mode=opt=2;sanitize=0; "
                      b"hanabi-build-mode=opt=0;sanitize=0;", False),
    ]
    caught = 0
    with tempfile.TemporaryDirectory() as tmp:
        for i, (want, body, ok) in enumerate(cases):
            path = pathlib.Path(tmp) / f"case{i}"
            path.write_bytes(body)
            if accepts(want, mode_of(path)) == ok:
                caught += 1
            else:
                print(f"  selftest: MISSED case{i} ({want}, {body[:60]!r})")
    print(f"check_build_mode selftest: {caught}/{len(cases)} planted shapes judged right")
    return 0 if caught == len(cases) else 1


def main(argv) -> int:
    if argv == ["--selftest"]:
        return selftest()
    if len(argv) < 2 or argv[0] not in ("optimized", "sanitized", "--print"):
        print(__doc__, file=sys.stderr)
        return 2
    return check(argv[0], argv[1:])


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
