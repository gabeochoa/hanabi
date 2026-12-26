#!/usr/bin/env python3
"""Compile one object, from the shared cache when this machine has it.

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
    if any(full == d or full.startswith(d + os.sep) for d in dirs):
        return True
    # The same tree reached through a symlink (/tmp against /private/tmp).
    # The plain comparison runs first, so OpenSSL's homebrew symlink is
    # still matched the way include_dirs spells it.
    real = os.path.realpath(full)
    return any(real == os.path.realpath(d)
               or real.startswith(os.path.realpath(d) + os.sep) for d in dirs)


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
        if wanted not in [os.path.abspath(os.path.join(cwd, d)) for d in keep] and \
                os.path.realpath(wanted) not in \
                [os.path.realpath(os.path.join(cwd, d)) for d in keep]:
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


# ---- the shared compiler cache -------------------------------------------
#
# Zig's cache is per checkout and keeps one manifest per step, so a fresh
# worktree, a `make clean`, and flipping back to a branch you built an hour
# ago all recompile objects this machine already made byte for byte. That
# was the clean build: about fifty seconds of clang for a tree another
# checkout had just finished. This cache is content-addressed and shared
# by every checkout, in the shape ccache calls direct mode. A manifest,
# keyed by the compiler, the normalised command and the source's contents,
# lists the exact headers the last compile read; a hit re-hashes those
# files and hands back the stored object only when every one still matches.
#
# Three details are what make an object safe to move between checkouts.
# `-ffile-prefix-map` takes the checkout path out of the debug info and,
# more importantly, out of `source_location` -- widget identity hashes the
# call site's file, so before this the same widget had a different id in
# every checkout, and mixing cached objects would have given one binary
# two answers for one call site. The manifest also records the names of
# every header in the tree, because a new header that shadows an include
# changes a compile without changing any file the old compile read. And a
# precompiled header stays keyed to its own checkout: Apple clang records
# absolute input paths in a PCH and `-relocatable-pch` doesn't change that
# (measured -- a PCH from one worktree redefines every enumerator in
# another), and even in one checkout a restored PCH breaks `#pragma once`
# as soon as a header's mtime moves (measured: flipping a header back made
# clang include it twice, content validation notwithstanding). So a prelude
# is never restored. When the cache knows its exact inputs, the prelude step
# writes a small placeholder carrying the command that would build it, and
# the first unit that actually misses builds the real prelude under a lock
# before compiling. A build whose units all hit never pays for a prelude at
# all, which is most of what a clean build had left.
#
# `HANABI_COMPILE_CACHE=0` turns it off, another value names the directory,
# and `HANABI_COMPILE_CACHE_STATS=1` prints a hit or miss per compile.
# Anything the cache can't prove is a miss, and a miss is the compile that
# would have run anyway.

import fcntl
import hashlib
import json
import shutil
import time

_CACHE_VERSION = "hanabi-compile-cache-v1"
_HEADER_SUFFIXES = (".h", ".hpp", ".hh", ".inl", ".inc", ".def")


def _cache_dir() -> str | None:
    value = os.environ.get("HANABI_COMPILE_CACHE", "")
    if value.lower() in ("0", "off", "no", "false"):
        return None
    return value or os.path.expanduser("~/Library/Caches/hanabi/compile-v1")


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _file_sha(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _clone(src: str, dst: str) -> None:
    """An APFS clone where the filesystem allows it, a copy where it won't.

    Preludes run to hundreds of megabytes, so restoring one by copying
    would spend a noticeable part of what the cache just saved.
    """
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    if os.path.exists(dst):
        os.remove(dst)
    done = subprocess.run(["/bin/cp", "-c", src, dst],
                          capture_output=True)
    if done.returncode != 0:
        shutil.copyfile(src, dst)


class _Compile:
    """One compiler command, read once for the cache and the compile."""

    def __init__(self, argv: list[str], cwd: str, pch_depfile: str | None):
        self.argv, self.raw_cwd = argv, cwd
        self.cwd, self.pch_depfile = os.path.realpath(cwd), pch_depfile
        self.output = self.depfile = self.source = self.pch = None
        self.is_pch = "c++-header" in argv
        self.branding = None
        for i, arg in enumerate(argv):
            nxt = argv[i + 1] if i + 1 < len(argv) else None
            if arg == "-o":
                self.output = nxt
            elif arg == "-MF":
                self.depfile = nxt
            elif arg == "-c":
                self.source = nxt
            elif arg == "-include-pch":
                self.pch = nxt
        for d in include_dirs(argv, cwd):
            if os.path.basename(d) == "branding":
                self.branding = d

    def extra_flags(self) -> list[str]:
        flags = [f"-ffile-prefix-map={self.cwd}/="]
        if self.raw_cwd != self.cwd:
            flags.append(f"-ffile-prefix-map={self.raw_cwd}/=")
        # Any other spelling of this tree the command carries, through a
        # symlink the cwd didn't take.
        for arg in self.argv:
            real = os.path.realpath(arg)
            if arg.startswith("/") and real.startswith(self.cwd + os.sep) \
                    and not arg.startswith(self.cwd + os.sep):
                flags.append(f"-ffile-prefix-map={arg[:len(arg) - len(real) + len(self.cwd)]}/=")
        if self.branding:
            flags.append(f"-ffile-prefix-map={self.branding}=generated/branding")
        if self.is_pch or self.pch:
            # Content, not mtime: flipping branches touches headers whose
            # contents never moved, and a restored prelude has to survive it.
            flags.append("-fpch-validate-input-files-content")
        return flags

    def normalise(self, path: str) -> str | None:
        full = os.path.abspath(os.path.join(self.cwd, path))
        real = os.path.realpath(full)
        if real.startswith(self.cwd + os.sep):
            full = real
        if self.branding and (full == self.branding
                               or full.startswith(self.branding + os.sep)):
            return "<branding>" + full[len(self.branding):]
        if full.startswith(self.cwd + os.sep):
            return full[len(self.cwd) + 1:]
        if kept(full, self.cwd, include_dirs(self.argv, self.cwd)):
            return full  # OpenSSL: absolute on purpose, it's the same install
        return None

    def denormalise(self, path: str) -> str:
        if path.startswith("<branding>"):
            return self.branding + path[len("<branding>"):]
        if os.path.isabs(path):
            return path
        return os.path.join(self.cwd, path)

    def deps_of(self, depfile: str) -> list[tuple[str, str]] | None:
        try:
            words = tokens(open(depfile, encoding="utf-8",
                                errors="surrogateescape").read())
        except OSError:
            return None
        if len(words) < 2 or not words[0].endswith(":"):
            return None
        out = []
        for dep in words[1:]:
            name = self.normalise(dep)
            if name is None:
                return None  # the SDK, or something we don't understand
            out.append((name, _file_sha(self.denormalise(name))))
        return sorted(set(out))

    def header_names(self) -> str:
        names = []
        for root in ("src", "vendor", "tests", "tools"):
            for dirpath, dirs, files in os.walk(os.path.join(self.cwd, root)):
                dirs[:] = [d for d in dirs if d != ".git"]
                for f in files:
                    if f.endswith(_HEADER_SUFFIXES) or "." not in f:
                        names.append(os.path.relpath(
                            os.path.join(dirpath, f), self.cwd))
        return _sha("\n".join(sorted(names)).encode())

    def key(self) -> str | None:
        if not (self.output and self.depfile and self.source):
            return None
        if not os.path.isfile(os.path.join(self.cwd, self.source)):
            return None
        args, i = [], 0
        while i < len(self.argv):
            arg = self.argv[i]
            if arg in ("-o", "-MF"):
                i += 2
                continue
            if arg == "-MD":
                i += 1
                continue
            if arg == "-include-pch":
                args += [arg, "<pch:" + os.path.basename(self.argv[i + 1]) + ">"]
                i += 2
                continue
            if self.branding and os.path.abspath(
                    os.path.join(self.cwd, arg)) == self.branding:
                args.append("<branding>")
                i += 1
                continue
            # A path may arrive through a symlink the cwd didn't take
            # (/var against /private/var), so resolve anything that exists.
            for flag in ("-I", "-isystem", "-iquote", ""):
                rest = arg[len(flag):] if flag and arg.startswith(flag) else arg
                if rest.startswith("/") and os.path.exists(rest):
                    arg = flag + os.path.realpath(rest)
                    break
            args.append(arg.replace(self.cwd + "/", "").replace(self.cwd, "."))
            i += 1
        version = subprocess.run([self.argv[0], "--version"],
                                 capture_output=True, text=True).stdout
        parts = [_CACHE_VERSION, version, *args,
                 "prefix-maps-v1",
                 os.environ.get("SDKROOT", ""), os.environ.get("CPATH", ""),
                 _file_sha(os.path.join(self.cwd, self.source))]
        if self.pch_depfile:
            deps = self.deps_of(self.pch_depfile)
            if deps is None:
                return None
            parts.append(json.dumps(deps))
        return _sha("\0".join(parts).encode())


def _manifest_path(cache: str, key: str) -> str:
    return os.path.join(cache, "manifests", key[:2], key + ".json")


_PLACEHOLDER = b"hanabi lazy prelude\n"


def _materialise_pch(c: _Compile) -> int:
    """Build a placeholder prelude for real, once, whoever needs it first."""
    pch = os.path.join(c.cwd, c.pch)
    try:
        head = open(pch, "rb").read(len(_PLACEHOLDER))
    except OSError:
        return 0
    if head != _PLACEHOLDER:
        return 0
    with open(pch + ".lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        body = open(pch, "rb").read()
        if not body.startswith(_PLACEHOLDER):
            return 0
        argv = json.loads(body[len(_PLACEHOLDER):])
        out, i = [], 0
        while i < len(argv):
            if argv[i] in ("-o", "-MF"):
                i += 2
                continue
            if argv[i] == "-MD":
                i += 1
                continue
            out.append(argv[i]); i += 1
        tmp = pch + f".real{os.getpid()}"
        prelude = _Compile(argv, c.cwd, None)
        done = subprocess.run([*out, *prelude.extra_flags(), "-o", tmp],
                              capture_output=True, text=True,
                              errors="surrogateescape")
        sys.stdout.write(done.stdout); sys.stderr.write(done.stderr)
        if done.returncode != 0:
            return done.returncode
        os.rename(tmp, pch)
        return 0


def _cache_lookup(cache: str, key: str, c: _Compile) -> bool:
    try:
        entries = json.load(open(_manifest_path(cache, key)))["entries"]
    except Exception:  # noqa: BLE001
        return False
    names = c.header_names()
    for entry in entries:
        if entry.get("names") != names:
            continue
        obj = os.path.join(cache, "objects", entry["object"]) if entry.get("object") else None
        if not c.is_pch and not (obj and os.path.isfile(obj)):
            continue
        try:
            if any(_file_sha(c.denormalise(p)) != h for p, h in entry["deps"]):
                continue
        except OSError:
            continue
        output = os.path.join(c.cwd, c.output)
        os.makedirs(os.path.dirname(output), exist_ok=True)
        if c.is_pch:
            with open(output, "wb") as f:
                f.write(_PLACEHOLDER + json.dumps(c.argv).encode())
        else:
            _clone(obj, output)
        body = " \\\n  ".join(escape(c.denormalise(p)) for p, _ in entry["deps"])
        depfile = os.path.join(c.cwd, c.depfile)
        os.makedirs(os.path.dirname(depfile), exist_ok=True)
        with open(depfile, "w", encoding="utf-8") as f:
            f.write(f"{escape(c.output)}: \\\n  {body}\n")
        if entry.get("stderr"):
            sys.stderr.write(entry["stderr"].replace("<tree>", c.cwd))
        if obj and os.path.isfile(obj):
            os.utime(obj)
        return True
    return False


def _cache_store(cache: str, key: str, c: _Compile, stderr: str) -> None:
    deps = c.deps_of(os.path.join(c.cwd, c.depfile))
    if deps is None:
        return
    output = os.path.join(c.cwd, c.output)
    digest = None
    if not c.is_pch:  # a prelude is rebuilt on demand, never restored
        digest = _file_sha(output)
        obj = os.path.join(cache, "objects", digest)
        if not os.path.isfile(obj):
            tmp = obj + f".tmp{os.getpid()}"
            _clone(output, tmp)
            os.rename(tmp, obj)
    entry = {"deps": deps, "names": c.header_names(), "object": digest,
             "stderr": stderr.replace(c.cwd, "<tree>")}
    path = _manifest_path(cache, key)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        try:
            entries = json.load(open(path))["entries"]
        except Exception:  # noqa: BLE001
            entries = []
        entries = [e for e in entries if e != entry][:7]
        tmp = path + f".tmp{os.getpid()}"
        with open(tmp, "w") as f:
            json.dump({"entries": [entry, *entries]}, f)
        os.rename(tmp, path)
    _maybe_prune(cache)


def _maybe_prune(cache: str) -> None:
    """Oldest objects out first, checked at most hourly across every build.

    Preludes are big and a laptop disk isn't, so the cache has a ceiling
    rather than growing until somebody notices.
    """
    marker = os.path.join(cache, "pruned")
    try:
        if time.time() - os.path.getmtime(marker) < 3600:
            return
    except OSError:
        pass
    os.makedirs(cache, exist_ok=True)
    with open(marker, "w") as f:
        f.write(str(time.time()))
    cap = int(float(os.environ.get("HANABI_COMPILE_CACHE_GB", "16")) * 1e9)
    objects = []
    directory = os.path.join(cache, "objects")
    if not os.path.isdir(directory):
        return
    for name in os.listdir(directory):
        path = os.path.join(directory, name)
        try:
            st = os.stat(path)
        except OSError:
            continue
        objects.append((st.st_mtime, st.st_size, path))
    total = sum(size for _, size, _ in objects)
    for _, size, path in sorted(objects):
        if total <= cap:
            break
        try:
            os.remove(path)
            total -= size
        except OSError:
            pass


def main(argv: list[str]) -> int:
    pch_depfile = None
    if len(argv) >= 2 and argv[0] == "--pch-depfile":
        pch_depfile, argv = argv[1], argv[2:]
    if not argv:
        print("compile_object.py: no compiler command given", file=sys.stderr)
        return 2
    c = _Compile(argv, os.getcwd(), pch_depfile)
    cache, key = _cache_dir(), None
    if cache:
        try:
            key = c.key()
            if key and _cache_lookup(cache, key, c):
                if os.environ.get("HANABI_COMPILE_CACHE_STATS"):
                    print(f"compile-cache hit {c.source}", file=sys.stderr)
                return 0
        except Exception:  # noqa: BLE001 -- a cache may never break a build
            key = None
    if os.environ.get("HANABI_COMPILE_CACHE_STATS"):
        print(f"compile-cache miss {c.source}", file=sys.stderr)
    if c.pch:
        rc = _materialise_pch(c)
        if rc:
            return rc
    done = subprocess.run([*argv, *c.extra_flags()],
                          capture_output=True, text=True,
                          errors="surrogateescape")
    # A warning has to reach zig exactly as clang wrote it, and the cache
    # stores it so a hit says the same thing a compile would have.
    sys.stdout.write(done.stdout)
    sys.stderr.write(done.stderr)
    if done.returncode != 0:
        return done.returncode
    if c.depfile:
        try:
            filter_depfile(c.depfile, argv, os.getcwd(), pch_depfile)
        except Exception:  # noqa: BLE001 -- see the module docstring
            pass
    if cache and key:
        try:
            _cache_store(cache, key, c, done.stderr)
        except Exception:  # noqa: BLE001
            pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
