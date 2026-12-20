#!/usr/bin/env python3
"""Refuse to compile against a vendor/afterhours that is not the pinned one.

`git pull` moves this repo without moving its submodule, and nothing in the
build used to notice: the first symptom was a C++ error three headers down
("no member named 'with_focus_ring_thickness'"), a minute into compiling
src/main.cpp, pointing at hanabi code that was not wrong. This check runs
before any compile and says the one thing that is actually true, with the
command that fixes it.

What it compares is the gitlink in the index -- what
`git submodule update` would check out, and what a staged pin bump already
says -- against vendor/afterhours's HEAD. Three shapes deliberately pass:

  * no git metadata (a tarball, an export, a copy) with the vendor tree
    present: there is no pin to compare against, so there is nothing to say;
  * a vendor tree that is not itself a checkout, for the same reason;
  * a dirty vendor at the pinned commit, which warns on stderr and builds,
    because trying a proof patch in place is ordinary work here.

Deliberate vendor work at another commit stages the new pin
(`git add vendor/afterhours`) or says so for one build, with
`-Dallow-vendor-mismatch=true` or HANABI_ALLOW_VENDOR_MISMATCH=1. The check
never updates anything itself: a build that quietly moves a working tree,
dirty or not, is worse than one that stops.
"""
from __future__ import annotations

import os
import re
import subprocess
import sys
from pathlib import Path

SUBMODULE = "vendor/afterhours"
UPDATE = "git submodule update --init --recursive"
ESCAPE = (
    "Deliberate vendor work: stage the new pin with "
    "`git add vendor/afterhours`, or build with "
    "-Dallow-vendor-mismatch=true (HANABI_ALLOW_VENDOR_MISMATCH=1)."
)


def git(root: Path, *args: str) -> str | None:
    try:
        done = subprocess.run(
            ["git", *args], cwd=root, capture_output=True, text=True, timeout=10
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if done.returncode != 0:
        return None
    return done.stdout.strip()


def short(sha: str) -> str:
    return sha[:8]


def check(root: Path) -> int:
    if os.environ.get("HANABI_ALLOW_VENDOR_MISMATCH") == "1":
        return 0
    vendor = root / SUBMODULE
    # rev-parse --git-dir rather than a .git probe: a worktree's .git is a
    # file, and a checkout nested inside some other repo would otherwise
    # answer with the parent's metadata. The prefix has to be empty, which
    # says this directory is its own work tree root.
    in_git = git(root, "rev-parse", "--show-prefix") == ""
    if not (vendor / "src").is_dir():
        if in_git:
            print(
                f"hanabi: {SUBMODULE} is empty, so run `{UPDATE}` from the "
                "repo root and build again.",
                file=sys.stderr,
            )
        else:
            print(
                f"hanabi: {SUBMODULE} is empty and this tree has no git "
                "metadata, so clone with `git clone --recurse-submodules` "
                "instead of building from this export.",
                file=sys.stderr,
            )
        return 1
    if not in_git:
        return 0
    if git(vendor, "rev-parse", "--show-prefix") != "":
        return 0
    actual = git(vendor, "rev-parse", "--verify", "--quiet", "HEAD")
    pinned = git(root, "rev-parse", "--verify", "--quiet", f":{SUBMODULE}")
    if pinned is None:
        pinned = git(root, "rev-parse", "--verify", "--quiet", f"HEAD:{SUBMODULE}")
    if not actual or not pinned:
        # Unmerged gitlink, a repo with no commit yet, git itself missing:
        # none of these is a statement this checker can make truthfully, and
        # guessing would block builds it knows nothing about.
        return 0
    if not re.fullmatch(r"[0-9a-f]{40,64}", actual) or not re.fullmatch(
        r"[0-9a-f]{40,64}", pinned
    ):
        return 0
    if actual != pinned:
        print(
            f"hanabi: {SUBMODULE} is at {short(actual)} but this tree pins "
            f"{short(pinned)}, so run `{UPDATE}` from the repo root and "
            "build again.",
            file=sys.stderr,
        )
        print(f"  {ESCAPE}", file=sys.stderr)
        return 1
    dirty = git(vendor, "status", "--porcelain", "--untracked-files=no")
    if dirty:
        print(
            f"hanabi: {SUBMODULE} is at the pinned {short(pinned)} with "
            "local changes; building against them.",
            file=sys.stderr,
        )
    return 0


def main(argv: list[str]) -> int:
    root = Path(argv[0]).resolve() if argv else Path(__file__).resolve().parents[1]
    return check(root)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
