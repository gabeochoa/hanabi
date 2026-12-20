#!/usr/bin/env python3
"""build.zig's e2e_sources list still describes the tree.

The scripted-UI build defines AFTER_HOURS_ENABLE_E2E_TESTING only for the
sources in that list, and links the app's own objects for the rest. That is
worth about a third of the twin's compile, and it is only safe while the list
is exactly the set of sources whose translation changes under the define: a
source missing from it would silently link an object with no test hooks in
it, and the failure would surface as a UI script that cannot see the app
rather than as anything pointing here.

So this recomputes the set the cheap way and compares. A source reaches the
define when its include closure -- quoted includes from the including file,
angle includes from vendor/, vendor/afterhours/vendor and the repo root, plus
the force-included build_config.h -- contains a file that branches on the
macro. Conditional includes count whether or not the condition holds, which
can only put a source on the list unnecessarily; that is the safe direction,
and it is what preprocessing all 25 sources both ways agreed with when the
list was made. An include this parser cannot read at all (a macro include, an
include_next) is a failure rather than a shrug, because it means the closure
stopped describing the compiler's.
"""
from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MACRO = "AFTER_HOURS_ENABLE_E2E_TESTING"
INCLUDE = re.compile(r'^\s*#\s*(?:include|import)\s*([<"])([^>"]+)[>"]', re.M)
OPAQUE = re.compile(
    r"^\s*#\s*(?:include_next\b|(?:include|import)(?:\s+(?![<\"])|(?=[^\s<\"])))",
    re.M)
BRANCH = re.compile(rf"^\s*#\s*(?:if|ifdef|ifndef|elif)\b.*\b{MACRO}\b", re.M)


def source_list(text: str, name: str) -> list[str]:
    m = re.search(rf"const {name} = \[_\]\[\]const u8\{{(.*?)\}};", text, re.S)
    if not m:
        raise SystemExit(f"check_e2e_sources: cannot find `{name}` in build.zig")
    return re.findall(r'"([^"]+)"', m.group(1))


def reaches(root: pathlib.Path, src: str) -> tuple[bool, list[str]]:
    root = root.resolve()
    search = [root / "vendor", root / "vendor/afterhours/vendor", root]
    seen: set[pathlib.Path] = set()
    stack = [(root / src).resolve(), (root / "src/build_config.h").resolve()]
    opaque: list[str] = []
    found = False
    while stack:
        path = stack.pop()
        if path in seen:
            continue
        seen.add(path)
        try:
            text = path.read_text(errors="replace")
        except OSError:
            continue
        if BRANCH.search(text):
            found = True
        # Only the two codebases that can start branching on the macro.
        # The third-party headers under vendor/ carry macro includes behind
        # config defines this build never sets (MAGIC_ENUM_CONFIG_FILE,
        # FreeType), and documentation that spells "#include ..." in a
        # comment, neither of which is a hole in this closure.
        ours = (root / "src") in path.parents or \
            (root / "vendor/afterhours/src") in path.parents
        if ours and OPAQUE.search(text):
            opaque.append(str(path.relative_to(root)))
        for quote, name in INCLUDE.findall(text):
            candidates = [path.parent / name] if quote == '"' else []
            candidates += [d / name for d in search]
            if quote != '"':
                candidates.append(path.parent / name)
            for candidate in candidates:
                if candidate.is_file():
                    resolved = candidate.resolve()
                    if resolved not in seen:
                        stack.append(resolved)
                    break
    return found, sorted(set(opaque))


def check(root: pathlib.Path) -> list[str]:
    text = (root / "build.zig").read_text()
    sources = []
    for name in ("app_sources", "app_objc_sources", "app_arc_sources",
                 "app_stamp_source"):
        sources += source_list(text, name)
    listed = set(source_list(text, "e2e_sources"))
    problems = []
    for src in sources:
        found, opaque = reaches(root, src)
        for path in opaque:
            problems.append(
                f"{path}: an include this closure cannot read, so it no "
                f"longer proves build.zig's e2e_sources; teach "
                f"scripts/check_e2e_sources.py about it")
        if found and src not in listed:
            problems.append(
                f"{src}: reaches a {MACRO} branch but is not in build.zig's "
                f"e2e_sources, so the scripted-UI build would link the app's "
                f"object and lose its test hooks")
        if not found and src in listed:
            problems.append(
                f"{src}: in build.zig's e2e_sources but reaches no {MACRO} "
                f"branch any more; drop it and the twin shares the object")
    for src in sorted(listed - set(sources)):
        problems.append(f"{src}: in e2e_sources but is not an app source")
    return problems


def main() -> int:
    problems = check(ROOT)
    if problems:
        print("check_e2e_sources: build.zig and the tree disagree:")
        for problem in sorted(set(problems)):
            print(f"  {problem}")
        return 1
    print("check_e2e_sources: the scripted-UI sources are exactly the ones "
          "that reach an e2e branch")
    return 0


if __name__ == "__main__":
    sys.exit(main())
