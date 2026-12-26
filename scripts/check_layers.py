#!/usr/bin/env python3
"""The three libraries still point one way.

build.zig states the layers -- libhanabi_core.a, libhanabi_client.a on top
of it, libhanabi_ui.a on top of both, and a thin app -- but an archive
doesn't enforce anything by itself. A client source that started including
a sidebar header would still compile, still link, and quietly make
`zig build client` build half a window. This recomputes the boundary from
the tree, so that include fails in source checks instead.

Every file under src/ belongs to a layer. src/core, most of src/search and
the utilities that draw nothing are core; src/api and the socket are the
client; everything else is UI, which is the safe answer for a new file.
The rules are the dependency direction, said about direct includes because
a chain of allowed includes can't reach a forbidden layer:

  * a core file names only core files, and no Afterhours, AppKit, Metal,
    Sokol, HTTP or socket header;
  * a client file names core or client files, and nothing that draws;
  * build.zig's source lists agree with those layers, and each compiled
    source appears in exactly one library (or the app);
  * the core and client test lists are claims about whole include
    closures, frameworks included, so `zig build test-core` can't grow a
    socket by way of a header three includes down.

A UI test isn't held to anything here. Most tests name a UI header, and a
checker that demanded they didn't would only teach people to argue with
it. --selftest plants each defect in a scratch tree, because a boundary
check nobody has seen fail is a comment with a shebang.
"""
from __future__ import annotations

import pathlib
import posixpath
import re
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
INCLUDE = re.compile(r'^\s*#\s*(?:include|import)\s*([<"])([^>"]+)[>"]', re.M)
CORE, CLIENT, UI = 0, 1, 2
NAMES = ("core", "client", "ui")

# Shared, pure headers that live at the root because both sides read them.
CORE_ROOT = {
    "src/version.h", "src/build_stamp.h", "src/appearance_overrides.h",
    "src/message_index_limits.h", "src/transcript_cache_limits.h",
    "src/text_zoom.h", "src/line_spacing.h", "src/quit_confirmation.h",
    "src/paste_image.h",
}
# Utilities that draw, measure a frame, or hold a texture. The rest of
# src/util is arithmetic and text, which the client needs as much as the UI.
UI_UTIL = {
    "gfx_resize", "bounds_audit", "stress", "soak", "prewarm", "clipboard",
    "scroll_prefs", "wrap_count", "mem_ladder", "click_sweep", "draw_budget",
    "texture_budget", "gpu_mem", "atlas_guard", "text_cache", "text_epoch",
    "autorelease", "spotlight_catalog",
}
UI_EXTERNAL = (
    "afterhours/", "AppKit", "Metal", "Cocoa", "sokol", "raylib", "WebKit",
    "Carbon", "QuartzCore", "CoreText", "ScreenCaptureKit", "AVFoundation",
    "UserNotifications", "CoreSpotlight", "UniformTypeIdentifiers", "Intents",
)
NET_EXTERNAL = ("httplib", "Foundation", "CFNetwork", "sys/socket", "curl", "openssl")
LIBRARIES = {
    "core_sources": CORE, "client_sources": CLIENT,
    "client_arc_sources": CLIENT, "ui_sources": UI,
    "ui_objc_sources": UI, "ui_arc_sources": UI,
}


def layer(path: str) -> int:
    if path in CORE_ROOT or path.startswith("src/core/"):
        return CORE
    if path.startswith("src/search/"):
        # The find memo carries the find bar's operators, so it's UI with
        # the bar; the index and the suggestions aren't.
        return UI if path == "src/search/find_memo.h" else CORE
    if path.startswith("src/util/"):
        stem = pathlib.PurePosixPath(path).stem
        if stem == "no_sigpipe":
            return CLIENT
        return UI if stem in UI_UTIL else CORE
    if path.startswith("src/api/") or path.startswith("src/ws_socket"):
        return CLIENT
    return UI


def source_list(text: str, name: str) -> list[str]:
    m = re.search(rf"const {name} = \[_\]\[\]const u8\{{(.*?)\}};", text, re.S)
    if not m:
        raise SystemExit(f"check_layers: cannot find `{name}` in build.zig")
    return re.findall(r'"([^"]+)"', m.group(1))


class Tree:
    def __init__(self, root: pathlib.Path):
        self.root = root
        self.files = {str(p.relative_to(root)) for p in (root / "src").rglob("*")
                      if p.is_file()}
        self._edges: dict[str, tuple[list[str], list[str]]] = {}

    def edges(self, path: str) -> tuple[list[str], list[str]]:
        if path in self._edges:
            return self._edges[path]
        ours, external = [], []
        try:
            text = (self.root / path).read_text(errors="replace")
        except OSError:
            text = ""
        for quote, name in INCLUDE.findall(text):
            found = None
            if quote == '"':
                for candidate in (
                        posixpath.normpath(posixpath.join(posixpath.dirname(path), name)),
                        posixpath.normpath("src/" + name)):
                    if candidate in self.files:
                        found = candidate
                        break
            (ours if found else external).append(found or name)
        self._edges[path] = (ours, external)
        return self._edges[path]

    def closure(self, starts) -> set[str]:
        seen, stack = set(), list(starts)
        while stack:
            path = stack.pop()
            if path in seen:
                continue
            seen.add(path)
            stack += self.edges(path)[0]
        return seen




def external_problem(path: str, own: int, name: str) -> str | None:
    if own < UI and any(k in name for k in UI_EXTERNAL):
        return (f"{path}: a {NAMES[own]} file includes {name}, which draws; "
                "move the code up a layer or the shared part down into src/core")
    if own == CORE and any(k in name for k in NET_EXTERNAL):
        return (f"{path}: a core file includes {name}, which talks to a "
                "network; that belongs in the client")
    return None


def check(root: pathlib.Path) -> list[str]:
    tree = Tree(root)
    text = (root / "build.zig").read_text()
    problems = []

    for path in sorted(tree.files):
        own = layer(path)
        if own == UI:
            continue
        ours, external = tree.edges(path)
        for other in ours:
            if layer(other) > own:
                problems.append(
                    f"{path}: a {NAMES[own]} file includes {other} "
                    f"({NAMES[layer(other)]}); dependencies point down, so the "
                    "shared part belongs in src/core or the caller belongs "
                    "up a layer")
        for name in external:
            if problem := external_problem(path, own, name):
                problems.append(problem)

    compiled = {}
    for name, own in LIBRARIES.items():
        for src in source_list(text, name):
            if src in compiled:
                problems.append(f"{src}: in both {compiled[src]} and {name}")
            compiled[src] = name
            if layer(src) != own:
                problems.append(
                    f"{src}: build.zig puts it in {name}, but its layer is "
                    f"{NAMES[layer(src)]}")
    app = source_list(text, "app_sources") + source_list(text, "app_stamp_source")
    for src in app:
        if src in compiled:
            problems.append(f"{src}: in the app and in {compiled[src]}")
    for src in sorted(f for f in tree.files if f.endswith((".cpp", ".mm"))):
        if src not in compiled and src not in app:
            problems.append(f"{src}: compiled by no library and not by the app")

    # A prelude is an input no source spells, so a client source handed the
    # library prelude would reach Afterhours without naming it anywhere.
    for name in ("library_prelude_sources",):
        for src in source_list(text, name):
            if layer(src) != UI:
                problems.append(f"{src}: a {NAMES[layer(src)]} source takes the UI library prelude")

    rows = {}
    for name, kind, arc, srcs, fws in re.findall(
            r'\.\{ \.name = "([a-z0-9_]+)", \.kind = \.(\w+), \.arc = (true|false), '
            r'\.srcs = &\.\{ ([^}]*) \}, \.frameworks = &\.\{ ([^}]*) \} \}', text):
        rows[name] = (re.findall(r'"([^"]+)"', srcs), re.findall(r'"([^"]+)"', fws))
    run = set(source_list(text, "run_by_default"))
    for list_name, own in (("core_tests", CORE), ("client_tests", CLIENT)):
        for name in source_list(text, list_name):
            if name not in rows or name not in run:
                problems.append(f"{name}: in {list_name} but not a test that runs by default")
                continue
            srcs, frameworks = rows[name]
            seen = tree.closure(srcs)
            reached = max([layer(f) for f in seen if f.startswith("src/")] + [CORE])
            why = sorted(f for f in seen if f.startswith("src/") and layer(f) > own)
            external = [e for f in seen for e in tree.edges(f)[1]]
            bad_external = sorted({e for e in external if external_problem(name, own, e)})
            if any(k in e for e in external for k in UI_EXTERNAL):
                reached = UI
            elif any(k in e for e in external for k in NET_EXTERNAL):
                reached = max(reached, CLIENT)
            if any(fw not in ("Foundation", "CFNetwork") for fw in frameworks):
                reached, why = UI, why + frameworks
            elif frameworks:
                reached = max(reached, CLIENT)
            if reached > own:
                problems.append(
                    f"{name}: listed in {list_name}, but its closure reaches "
                    f"{NAMES[reached]} ({', '.join((why + bad_external)[:3])}); "
                    "drop it from the list or break the include")
            elif reached < own:
                problems.append(
                    f"{name}: listed in {list_name}, but nothing it reaches "
                    f"leaves {NAMES[reached]}; move it down so the faster "
                    "subset keeps it")
    listed = source_list(text, "core_tests") + source_list(text, "client_tests")
    for name in sorted(set(listed)):
        if listed.count(name) > 1:
            problems.append(f"{name}: listed as both a core and a client test")
    return sorted(set(problems))


def selftest() -> int:
    build = '''
const core_sources = [_][]const u8{"src/util/process.cpp"};
const client_sources = [_][]const u8{"src/api/client.cpp"};
const client_arc_sources = [_][]const u8{};
const ui_sources = [_][]const u8{"src/ecs/unit.cpp"};
const ui_objc_sources = [_][]const u8{};
const ui_arc_sources = [_][]const u8{};
const app_sources = [_][]const u8{"src/main.cpp"};
const app_stamp_source = [_][]const u8{};
const library_prelude_sources = [_][]const u8{};
const core_tests = [_][]const u8{"test_core_one"};
const client_tests = [_][]const u8{"test_client_one"};
const run_by_default = [_][]const u8{ "test_core_one", "test_client_one" };
const tests = [_]TestSpec{
    .{ .name = "test_core_one", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_core_one.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_client_one", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_client_one.cpp" }, .frameworks = &.{  } },
};
'''
    files = {
        "src/util/process.cpp": '#include "../core/a.h"\n',
        "src/core/a.h": "#pragma once\n",
        "src/api/client.cpp": '#include "../core/a.h"\n#include <httplib.h>\n',
        "src/ecs/unit.cpp": '#include "../ui/b.h"\n',
        "src/ui/b.h": "#pragma once\n#include <afterhours/ah.h>\n",
        "src/main.cpp": "",
        "tests/unit/test_core_one.cpp": '#include "../../src/core/a.h"\n',
        "tests/unit/test_client_one.cpp": '#include "../../src/api/c.h"\n',
        "src/api/c.h": "#pragma once\n",
    }
    defects = {
        "a client file reaches the UI": ("src/api/client.cpp", '#include "../ui/b.h"\n'),
        "a core file reaches the network": ("src/core/a.h", "#pragma once\n#include <httplib.h>\n"),
        "a core header reaches the client": ("src/core/a.h", '#pragma once\n#include "../api/c.h"\n'),
        "a core test grows a UI closure": (
            "tests/unit/test_core_one.cpp", '#include "../../src/ui/b.h"\n'),
        "a client test is really core": (
            "tests/unit/test_client_one.cpp", '#include "../../src/core/a.h"\n'),
        "a source no library compiles": ("src/api/orphan.cpp", ""),
    }
    failed = []
    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp)
        def write(extra=None):
            for path, body in {**files, **(extra or {})}.items():
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                (root / path).write_text(body)
            (root / "build.zig").write_text(build)
        write()
        if check(root):
            failed.append(f"the clean tree didn't pass: {check(root)}")
        for label, (path, body) in defects.items():
            write({path: body})
            if not check(root):
                failed.append(f"{label} passed")
            write()
            (root / "src/api/orphan.cpp").unlink(missing_ok=True)
    if failed:
        print("check_layers selftest: FAIL: " + "; ".join(failed))
        return 1
    print(f"check_layers selftest: {len(defects)} planted defects refused, clean tree passes")
    return 0


def main(argv) -> int:
    if argv == ["--selftest"]:
        return selftest()
    if argv:
        print(f"check_layers: unknown argument {argv[0]}", file=sys.stderr)
        return 2
    problems = check(ROOT)
    if problems:
        print("check_layers: the libraries don't point one way:")
        for problem in problems:
            print(f"  {problem}")
        return 1
    counts = {NAMES[n]: sum(1 for f in Tree(ROOT).files if layer(f) == n) for n in range(3)}
    print("check_layers: core < client < ui holds for "
          + ", ".join(f"{v} {k} files" for k, v in counts.items())
          + ", and for the core and client tests")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
