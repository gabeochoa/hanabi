#!/usr/bin/env python3
"""Compile one object, then take the SDK out of its depfile.

Clang's -MD names every header it opened, and on this project 97% of them
are the macOS SDK and libc++: 267 depfiles carried 260,298 entries, of
which about 6,900 were hanabi or its vendored libraries. Zig opens every
entry to decide a cache hit and hashes every entry after a compile, so the
SDK was most of what a build spent its wall clock on -- a no-op
`zig build tests-build` took 41s with no compiler running at all, and clean
builds made progress in waves while finished compiles were still having
their SDK headers hashed.

-MMD is the usual answer and it is the wrong one here: it drops system
headers, and vendor/ comes in through -isystem so that its warnings are not
hanabi's, so -MMD would quietly stop rebuilding anything when afterhours
changes. That is the footgun check_submodule_pin.py was just added to close.

So this keeps a dependency when it is inside the repo, or inside an include
directory the command named explicitly (-I / -isystem / -iquote, which is
how OpenSSL and the generated branding header stay tracked), and drops the
rest. What is given up is exactly what -MMD gives up on purpose: an SDK or
toolchain update does not by itself recompile the tree. Zig never tracked
the compiler's version either, so that was already true of the binary doing
the compiling; `make clean` is the answer after an Xcode update, and the
README says so.

A unit that starts from a precompiled prelude also drops the headers that
prelude's own depfile names. The precompiled header is already a file input
of the unit's node, and it rebuilds whenever one of those headers changes,
so naming them again in twenty-odd units only made zig open and hash the
same few hundred headers twenty-odd times to prove a no-op. What stays is
the source and every header the unit read beyond its prelude.

If anything here cannot be read or parsed, the depfile is left exactly as
clang wrote it. A slow build is a much better failure than a stale object.
"""
from __future__ import annotations

import os
import subprocess
import sys


def tokens(text: str) -> list[str]:
    """Depfile words, with make's escaping taken off."""
    out: list[str] = []
    word: list[str] = []
    i = 0
    while i < len(text):
        ch = text[i]
        if ch == "\\" and i + 1 < len(text):
            nxt = text[i + 1]
            if nxt in "\n\r":
                i += 2
                if word:
                    out.append("".join(word))
                    word = []
                continue
            word.append(nxt)
            i += 2
            continue
        if ch == "$" and text[i + 1:i + 2] == "$":
            word.append("$")
            i += 2
            continue
        if ch in " \t\n\r":
            if word:
                out.append("".join(word))
                word = []
            i += 1
            continue
        word.append(ch)
        i += 1
    if word:
        out.append("".join(word))
    return out


def escape(path: str) -> str:
    return (
        path.replace("\\", "\\\\")
        .replace("$", "$$")
        .replace(" ", "\\ ")
        .replace("#", "\\#")
    )


def include_dirs(argv: list[str], cwd: str) -> list[str]:
    dirs: list[str] = []
    takes_next = {"-I", "-isystem", "-iquote", "-idirafter", "-iframework"}
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg in takes_next and i + 1 < len(argv):
            dirs.append(argv[i + 1])
            i += 2
            continue
        for flag in ("-isystem", "-iquote", "-I"):
            if arg.startswith(flag) and len(arg) > len(flag):
                dirs.append(arg[len(flag):])
                break
        i += 1
    # abspath, not realpath: the depfile spells OpenSSL through
    # homebrew/opt/openssl@3, and resolving that symlink on one side of the
    # comparison only would drop it.
    return [os.path.abspath(os.path.join(cwd, d)) for d in dirs]


def kept(path: str, cwd: str, dirs: list[str]) -> bool:
    full = os.path.abspath(os.path.join(cwd, path))
    return any(full == d or full.startswith(d + os.sep) for d in dirs)


def filter_depfile(depfile: str, argv: list[str], cwd: str,
                   pch_depfile: str | None = None) -> bool:
    """True when the depfile was rewritten; False to leave clang's alone."""
    try:
        with open(depfile, encoding="utf-8", errors="surrogateescape") as f:
            text = f.read()
    except OSError:
        return False
    words = tokens(text)
    if len(words) < 2 or not words[0].endswith(":"):
        return False
    target, deps = words[0][:-1], words[1:]
    dirs = [os.path.abspath(cwd), *include_dirs(argv, cwd)]
    keep = [d for d in deps if kept(d, cwd, dirs)]
    if pch_depfile:
        try:
            with open(pch_depfile, encoding="utf-8",
                      errors="surrogateescape") as f:
                prelude = tokens(f.read())
        except OSError:
            return False
        if len(prelude) < 2 or not prelude[0].endswith(":"):
            return False
        covered = {os.path.abspath(os.path.join(cwd, d))
                   for d in prelude[1:]}
        keep = [d for d in keep
                if os.path.abspath(os.path.join(cwd, d)) not in covered]
    # An empty or source-less result means the comparison is wrong about
    # this tree, not that the object has no dependencies. The source is
    # the file the command named after -c, and it has to be found by that
    # name rather than by position: this check used to assume the source
    # came first in clang's list, and on the current toolchain it
    # doesn't. Clang puts the SDK's SDKSettings.json first, through
    # -fdepfile-entry, so the positional check failed on every object and
    # the filter quietly left every depfile alone -- 260 depfiles
    # carrying 251,671 lines, with zig hashing the SDK after each compile
    # and again on each no-op build.
    source = None
    for i, arg in enumerate(argv):
        if arg == "-c" and i + 1 < len(argv):
            source = argv[i + 1]
    if not keep:
        return False
    if source is not None:
        wanted = os.path.abspath(os.path.join(cwd, source))
        if wanted not in [os.path.abspath(os.path.join(cwd, d)) for d in keep]:
            return False
    if len(keep) == len(deps):
        return False
    body = " \\\n  ".join(escape(d) for d in keep)
    try:
        with open(depfile, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.write(f"{escape(target)}: \\\n  {body}\n")
    except OSError:
        return False
    return True


def main(argv: list[str]) -> int:
    pch_depfile = None
    if len(argv) >= 2 and argv[0] == "--pch-depfile":
        pch_depfile, argv = argv[1], argv[2:]
    if not argv:
        print("compile_object.py: no compiler command given", file=sys.stderr)
        return 2
    # Inherit stdout and stderr: a warning has to reach zig exactly as clang
    # wrote it, and buffering it through here would only reorder it.
    done = subprocess.run(argv)
    if done.returncode != 0:
        return done.returncode
    depfile = None
    for i, arg in enumerate(argv):
        if arg == "-MF" and i + 1 < len(argv):
            depfile = argv[i + 1]
    if depfile:
        try:
            filter_depfile(depfile, argv, os.getcwd(), pch_depfile)
        except Exception:  # noqa: BLE001 -- see the module docstring
            pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
