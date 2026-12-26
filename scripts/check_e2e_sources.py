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
the force-included build_config.h and the prelude build.zig precompiles for
it -- contains a file that branches on the
macro. Conditional includes count whether or not the condition holds, which
can only put a source on the list unnecessarily; that is the safe direction,
and it is what preprocessing all 25 sources both ways agreed with when the
list was made. An include this parser cannot read at all (a macro include, an
include_next) is a failure rather than a shrug, because it means the closure
stopped describing the compiler's.

The prelude needs naming here because it's the one input no source spells:
clang gets it as -include-pch, so a prelude that grew a header branching on
the macro would change what its users translate to while their own include
closures still looked innocent. prelude_for below mirrors build.zig's
preludeFor, and reads its three lists out of build.zig rather than copying
them, so only the system-unit rule is stated twice.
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


def prelude_for(text: str, src: str) -> str | None:
    if src == "src/main.cpp":
        return "src/ecs/system_prelude.h"
    if src.startswith("src/ecs/main_pane_") and src.endswith("_unit.cpp"):
        return "src/ecs/main_pane_prelude.h"
    if src.startswith("src/ecs/") and src.endswith("_unit.cpp"):
        return "src/ecs/system_prelude.h"
    for name, header in (("library_prelude_sources", "src/library_prelude.h"),
                         ("http_prelude_sources", "src/api/http_prelude.h"),
                         ("api_prelude_sources", "src/api/api_prelude.h")):
        if src in source_list(text, name):
            return header
    return None


def reaches(root: pathlib.Path, src: str, prelude: str | None = None) -> tuple[bool, list[str]]:
    root = root.resolve()
    search = [root / "vendor", root / "vendor/afterhours/vendor", root]
    seen: set[pathlib.Path] = set()
    stack = [(root / src).resolve(), (root / "src/build_config.h").resolve()]
    if prelude:
        stack.append((root / prelude).resolve())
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
    for name in ("core_sources", "client_sources", "client_arc_sources", "ui_sources",
                 "ui_objc_sources", "ui_arc_sources", "app_sources",
                 "app_stamp_source"):
        sources += source_list(text, name)
    listed = set(source_list(text, "e2e_sources"))
    problems = []
    for src in sources:
        found, opaque = reaches(root, src, prelude_for(text, src))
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
