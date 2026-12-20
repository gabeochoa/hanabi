#!/usr/bin/env python3
"""Shared state in a header stays shared, now that the app has many units.

The app's systems compile apart (src/ecs/system_units.h), and two ordinary
ways of writing a header quietly stop working when that happens.

A namespace-scope `static` variable, or anything in an anonymous namespace,
gets one copy per translation unit. Nothing fails to link and nothing looks
wrong in the source; a singleton simply becomes one singleton per unit, and
whichever unit writes it isn't the one that reads it. Shared state here lives
in an inline function or a class method instead, because those keep one
definition however many units include them.

An inline variable whose initializer reads another inline variable is the
second one, and this tree has already paid for it. Within one unit the
initializers run in the order they're written, so `inline Tokens t = kDark;`
looked fine for as long as every system sat in main.cpp. Across units there
is no order: the linker keeps one initializer for each variable and runs them
in whatever sequence the objects arrived. The app segfaulted before main, on
--version, the first time the split build ran. Function-local statics don't
have the problem, since they're built by whoever asks first.

This checker holds both rules over src/. It reads lines rather than parsing
C++, so it knows the shapes this tree writes and says so: a declaration it
can't classify is left alone rather than guessed at, and --selftest plants
each defect to prove the ones it claims to catch still turn it red.
"""

import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# `inline Tokens t = ...;` and friends, at namespace scope. constexpr is a
# value the compiler folds, not state, and a function isn't a variable.
INLINE_VAR = re.compile(
    r"^\s*inline\s+(?!constexpr\b)(?:const\s+)?[\w:<>,\s\*&]+?\b(\w+)\s*=\s*(.+?);\s*$")
ANONYMOUS = re.compile(r"^\s*namespace\s*\{")
# A namespace-scope static variable. Class members and function locals are
# indented under their owner in this tree, and namespaces aren't indented at
# all, so column zero is what separates them.
NS_STATIC = re.compile(
    r"^static\s+(?!constexpr\b|const\b|inline\b|assert\b|cast\b)[\w:<>,\s\*&]+?\b\w+\s*(?:=|;|\{)")


def check(root: Path) -> list[str]:
    problems = []
    inline_vars = {}  # name -> (path, line)
    pending = []  # (path, line, name, initializer)

    for path in sorted((root / "src").rglob("*.h")):
        rel = path.relative_to(root)
        for number, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
            code = line.split("//", 1)[0]
            if ANONYMOUS.match(code):
                problems.append(
                    f"{rel}:{number}: an anonymous namespace in a header gives "
                    "every unit that includes it its own copy")
            if NS_STATIC.match(code) and "(" not in code.split("=")[0]:
                problems.append(
                    f"{rel}:{number}: a namespace-scope static in a header is "
                    "one variable per unit; put the state in an inline "
                    "function, which keeps one definition")
            match = INLINE_VAR.match(code)
            if match and "(" not in code.split("=", 1)[0]:
                name, initializer = match.groups()
                inline_vars[name] = (rel, number)
                pending.append((rel, number, name, initializer))

    for rel, number, name, initializer in pending:
        for other in inline_vars:
            if other == name:
                continue
            if re.search(rf"\b{re.escape(other)}\b", initializer):
                where, at = inline_vars[other]
                problems.append(
                    f"{rel}:{number}: {name} is initialized from {other} "
                    f"({where}:{at}), and nothing orders inline variable "
                    "initializers across translation units; ask a function "
                    "for the value instead")
    return problems


def selftest() -> int:
    cases = {
        "anonymous namespace": "namespace {\nint x = 1;\n}\n",
        "namespace static": "static int counter = 0;\n",
        "inline reads inline": "inline int base = 1;\ninline int copy = base;\n",
    }
    failures = []
    for name, text in cases.items():
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "src").mkdir()
            (root / "src" / "planted.h").write_text(text)
            if not check(root):
                failures.append(f"selftest: {name} wasn't caught")
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "src").mkdir()
        (root / "src" / "fine.h").write_text(
            "inline constexpr int kWidth = 4;\n"
            "inline int width = kWidth;\n"
            "inline int& counter() { static int n = 0; return n; }\n"
            "struct S { static int& state() { static int n = 0; return n; } };\n")
        found = check(root)
        if found:
            failures.append(f"selftest: ordinary shared state was refused: {found}")
    for failure in failures:
        print(failure)
    if not failures:
        print(f"check_header_state --selftest: {len(cases)} planted defects caught, "
              "ordinary shared state left alone")
    return 1 if failures else 0


def main(argv) -> int:
    if "--selftest" in argv:
        return selftest()
    problems = check(ROOT)
    for problem in problems:
        print(problem)
    if problems:
        print(f"check_header_state: {len(problems)} piece(s) of header state "
              "wouldn't survive separate units")
        return 1
    print("check_header_state: shared state in headers is shared, and no "
          "inline variable reads another")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
