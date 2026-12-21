#!/usr/bin/env python3
"""The tab-move fuzz: randomized drag/drop/reorder/split/close/reopen
sequences against the real scripted-UI harness, mock backend only.

    scripts/tab_fuzz.py --seeds 1..200 --steps 28 --jobs 6
    scripts/tab_fuzz.py --seeds 137            # replay one failure

Each seed gets its own home, cache, pasteboard and -- the part a script's
settings line cannot express -- its own layout-document.json, shaped the
way a relaunch leaves one: dozens of tabs, nested splits, a Multiplex
that is not the tab its strip is showing, a grid of cells, closed entries
still on the stack. That last shape matters more than it sounds. A group
created in-session materialises its cells as it grows, so a fuzz that only
ever builds layouts by clicking can never reach the state a relaunch
starts in, which is where the crash this fuzz was written for lived.

The moves themselves are the harness's own `tab_fuzz <seed> <steps>`
command (src/ecs/tab_fuzz_commands.h), because only the harness knows
where the tabs are this frame. This script owns the seeds, the starting
shapes, the isolation, and the verdict: a sequence fails on a sanitizer
report, a crash, a timeout, or the command's own invariant check, and the
seed is printed with the log left on disk.

Under -Dsanitize=true the reports arrive as module offsets
(ASAN_OPTIONS=symbolize=0): the sanitizer's own symbolizer was measured
hanging for minutes on this binary's debug map, while `dsymutil` plus
`atos` answer in seconds. The runner builds the dSYM once, next to the
logs, and symbolizes whatever a failing sequence printed.
"""

import argparse
import concurrent.futures
import json
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# The mock's own threads. Clones (HANABI_MOCK_SCALE) would give more ids and
# multiply every transcript on the way, which is the opposite of what a
# tab fuzz wants to spend its frames on.
THREADS = (
    [f"t{i}" for i in range(1, 11)]
    + [f"r{i}" for i in (1, 2, 4, 5, 6, 7, 8, 9, 10, 11)]
    + [f"bz{i}" for i in range(1, 7)]
)


class Layout:
    def __init__(self, rng):
        self.rng = rng
        self.n = 0

    def nid(self, prefix):
        self.n += 1
        return f"{prefix}-{self.n}"

    def panel(self, thread):
        return {"kind": "panel", "id": self.nid("panel"), "item": thread}

    def tabs(self, children, selected=None):
        out = {"kind": "tabs", "id": self.nid("tabs"), "children": children}
        if children:
            at = self.rng.randrange(len(children)) if selected is None else selected
            out["selected"] = children[min(at, len(children) - 1)]["id"]
        return out

    def split(self, axis, children):
        weights = [self.rng.uniform(0.5, 1.5) for _ in children]
        total = sum(weights)
        return {
            "kind": "split",
            "id": self.nid("split"),
            "axis": axis,
            "children": children,
            "sizes": [w / total for w in weights],
        }

    def group(self, threads, columns=None):
        """A Multiplex whose cells hold `threads`, a cell or two of them
        carrying a second tab so a mini strip has something to switch to."""
        cells = []
        at = 0
        while at < len(threads):
            take = 2 if at + 1 < len(threads) and self.rng.random() < 0.3 else 1
            cells.append(self.tabs([self.panel(t) for t in threads[at:at + take]]))
            at += take
        if len(cells) == 1:
            child = cells[0]
        else:
            cols = columns or self.rng.randint(1, min(4, len(cells)))
            rows = [cells[i:i + cols] for i in range(0, len(cells), cols)]
            lines = [
                row[0] if len(row) == 1 else self.split("row", row) for row in rows
            ]
            child = lines[0] if len(lines) == 1 else self.split("column", lines)
        return {
            "kind": "group",
            "id": self.nid("group"),
            "name": "Multiplex view",
            "child": child,
        }

    def strip(self, threads):
        return self.tabs([self.panel(t) for t in threads])


def starting_layout(seed):
    """(document, shape name, tab count, window). The shape cycles on the
    seed rather than coming out of the rng, so a run of N seeds covers
    every shape N/6 times instead of hoping the rng felt like it."""
    rng = random.Random(seed * 2654435761 % (2**32))
    lay = Layout(rng)
    threads = THREADS[:]
    rng.shuffle(threads)
    shape = seed % 6
    window = rng.choice([(1100, 760), (1500, 900), (1280, 820), (940, 700)])
    closed = []

    if shape == 0:
        # One long strip: reordering, overflow scroll, splits from scratch.
        used = threads[: rng.randint(10, 24)]
        root = lay.strip(used)
        name = "strip"
    elif shape == 1:
        # Nested splits, a column inside a row and the other way round.
        used = threads[: rng.randint(10, 20)]
        panes = rng.randint(3, 5)
        cuts = sorted(rng.sample(range(1, len(used)), panes - 1))
        groups, at = [], 0
        for cut in cuts + [len(used)]:
            groups.append(lay.strip(used[at:cut]))
            at = cut
        root = groups[0]
        for pane in groups[1:]:
            root = lay.split(rng.choice(["row", "column"]), [root, pane]
                             if rng.random() < 0.7 else [pane, root])
        name = "nested"
    elif shape in (2, 3):
        # A Multiplex beside ordinary tabs, unselected (2) or selected (3).
        # Two is the relaunch shape that crashed: the cells exist in the
        # document and nowhere else until somebody shows the group.
        cells = rng.randint(4, 10)
        rest = rng.randint(4, 10)
        used = threads[: cells + rest]
        group = lay.group(used[:cells])
        beside = [lay.panel(t) for t in used[cells:cells + rest // 2]]
        at = rng.randint(0, len(beside))
        children = beside[:at] + [group] + beside[at:]
        selected = children.index(group) if shape == 3 else rng.choice(
            [i for i in range(len(children)) if children[i] is not group] or [0])
        left = lay.tabs(children, selected)
        other = used[cells + rest // 2:]
        root = lay.split("row", [left, lay.strip(other)]) if other else left
        name = "hidden-multiplex" if shape == 2 else "selected-multiplex"
    elif shape == 4:
        # Many panes. Half of these run past the 32 the composer's fixed
        # arrays used to assume, which a person reaches by splitting a long
        # strip down a few dozen times -- no exotic input required.
        count = rng.choice([12, 18, 24, 33, 36])
        used = (threads * 2)[:count]
        # Ids repeat past the mock's own list, and the document refuses a
        # duplicate item, so the tail is empty cells and surface tabs: real
        # strip children with no thread behind them.
        seen, panes = set(), []
        for i, t in enumerate(used):
            if t in seen:
                t = f"hanabi:empty/fuzz-{seed}-{i}"
            seen.add(t)
            panes.append(lay.strip([t]))
        used = sorted(seen)
        root = lay.split(rng.choice(["column", "row"]), panes)
        name = f"many-panes-{count}"
    else:
        # Two Multiplexes and a closed stack: reopen has somewhere
        # interesting to land, and selecting one group hides the other.
        used = threads[: rng.randint(14, 22)]
        first = lay.group(used[:6])
        second = lay.group(used[6:11])
        left = lay.tabs([lay.panel(used[11]), first] +
                        [lay.panel(t) for t in used[12:14]], 0)
        right = lay.tabs([second] + [lay.panel(t) for t in used[14:]], 0)
        root = lay.split("row", [left, right])
        name = "two-multiplexes"

    # A closed stack on some seeds, naming places that may or may not still
    # exist by the time a reopen reaches them.
    if rng.random() < 0.5:
        for t in threads[len(used):len(used) + rng.randint(1, 3)]:
            if t in used:
                continue
            used.append(t)
            closed.append({
                "id": lay.nid("closed"),
                "node": lay.panel(t),
                "origin": {"window": "window-1", "parent": "tabs-gone",
                           "index": rng.randint(0, 5), "ancestors": [root["id"]],
                           "sibling": "", "siblingBefore": True, "how": "tab"},
            })

    def first_panel(node):
        if node["kind"] == "panel":
            return node["id"]
        for child in node.get("children", []) or ([node["child"]] if "child" in node else []):
            found = first_panel(child)
            if found:
                return found
        return ""

    items = {}
    for t in used:
        items[t] = {"kind": "emptyCell" if t.startswith("hanabi:empty/")
                    else "session"}
    doc = {
        "version": 1,
        "activeWindow": "window-1",
        "nextId": 10000,
        "sidebar": {"collapsed": False, "width": 280},
        "settings": {"maxDepth": 36, "minFraction": 0.1, "duplicates": False},
        "items": items,
        "windows": [{"id": "window-1", "root": root,
                     "info": {"showsSidebar": True,
                              "focused": first_panel(root)}}],
        "closed": closed,
    }
    return doc, name, len(used), window


def run_seed(seed, args):
    doc, shape, tabs, (width, height) = starting_layout(seed)
    home = args.out / f"seed-{seed}"
    if home.exists():
        shutil.rmtree(home)
    settings_dir = home / "Library/Application Support/hanabi"
    settings_dir.mkdir(parents=True)
    (home / "cache").mkdir()
    (settings_dir / "settings.json").write_text(json.dumps({
        "window_width": width, "window_height": height,
        "open_tabs": [], "active_tab": "", "theme": "dark",
        # The zoom switches on, so gestures and double-clicked handles are
        # part of the sequences rather than a state only their own scripts
        # ever reach.
        "experiments": {"pinchPaneZoom": True},
        "double_click_tab_handle_zoom": True}))
    (settings_dir / "layout-document.json").write_text(json.dumps(doc, indent=1))
    script = home / "fuzz.e2e"
    script.write_text(
        f"# tab fuzz seed {seed}: {shape}, {tabs} tabs, {width}x{height}\n"
        f"wait_frames 24\ntab_fuzz {seed} {args.steps}\nwait_frames 12\n")
    log = home / "log.txt"
    env = {
        **os.environ,
        "HOME": str(home),
        "HANABI_CONFIG": str(home / "no.json"),
        "HANABI_SETTINGS_JSON": str(home / "no2.json"),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "TZ": "UTC",
        "HANABI_MOCK_NOW": "1781524800",
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_BACKEND": "mock",
        "HANABI_E2E_HEADLESS_ONLY": "1",
        "HANABI_PASTEBOARD_NAME": f"hanabi-tab-fuzz-{seed}-{os.getpid()}",
        # symbolize=0 and the runner's own atos pass: see the header.
        "ASAN_OPTIONS": "abort_on_error=1:symbolize=0:allocator_may_return_null=1",
        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=0",
    }
    env.pop("HANABI_E2E_WINDOWED", None)
    started = time.time()
    with open(log, "wb") as out:
        proc = subprocess.Popen(
            [str(args.exe), "--e2e", str(script)], cwd=ROOT, env=env,
            stdout=out, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            rc = proc.wait(timeout=args.timeout)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            proc.wait()
            rc = "timeout"
    text = log.read_text(errors="replace")
    sanitizer = re.search(
        r"(AddressSanitizer: [a-z-]+|runtime error: [^\n]+|UndefinedBehaviorSanitizer)",
        text)
    invariant = re.search(r"tab_fuzz seed=\d+ step=[^\n]+", text)
    ok = rc == 0 and not sanitizer and "[PASS]" in text
    detail = ""
    if sanitizer:
        detail = sanitizer.group(1)
    elif invariant and not ok:
        detail = invariant.group(0)
    elif not ok:
        errors = [l for l in text.splitlines() if "E2E ERROR" in l or "FAIL" in l]
        detail = errors[0].strip() if errors else f"rc={rc}"
    return {
        "seed": seed, "shape": shape, "tabs": tabs, "ok": ok, "rc": rc,
        "seconds": round(time.time() - started, 1), "detail": detail,
        "log": str(log),
    }


def symbolize(result, exe, out):
    """Module offsets from a sanitizer report, through a dSYM built once."""
    text = Path(result["log"]).read_text(errors="replace")
    offsets = re.findall(re.escape(exe.name) + r":arm64\+(0x[0-9a-f]+)", text)
    if not offsets:
        return ""
    dsym = out / "hanabi_uitest.dSYM"
    dwarf = dsym / "Contents/Resources/DWARF" / exe.name
    if not dwarf.exists():
        subprocess.run(["dsymutil", "-o", str(dsym), str(exe)],
                       capture_output=True, timeout=300)
    if not dwarf.exists():
        return ""
    seen = list(dict.fromkeys(offsets))[:24]
    got = subprocess.run(
        ["atos", "-o", str(dwarf), "-l", "0x100000000", *seen],
        capture_output=True, text=True, timeout=120)
    lines = []
    for offset, line in zip(seen, got.stdout.splitlines()):
        lines.append(f"    {offset}  {line}")
    return "\n".join(lines)


def parse_seeds(text):
    seeds = []
    for part in text.split(","):
        part = part.strip()
        if ".." in part:
            lo, hi = part.split("..", 1)
            seeds.extend(range(int(lo), int(hi) + 1))
        elif part:
            seeds.append(int(part))
    return seeds


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--seeds", default="1..120",
                    help="1..200, or one seed to replay a failure")
    ap.add_argument("--steps", type=int, default=28,
                    help="moves per sequence (default 28)")
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--timeout", type=int, default=90,
                    help="seconds per sequence")
    ap.add_argument("--exe", type=Path, default=ROOT / "output/hanabi_uitest.exe")
    ap.add_argument("--out", type=Path,
                    default=Path("/tmp/hanabi-tab-fuzz"))
    ap.add_argument("--keep", action="store_true",
                    help="keep passing sequences' homes too")
    args = ap.parse_args()
    if not args.exe.exists():
        print(f"no harness at {args.exe}; build it first "
              f"(docs/SANITIZERS.md)", file=sys.stderr)
        return 2
    args.out.mkdir(parents=True, exist_ok=True)
    seeds = parse_seeds(args.seeds)
    print(f"tab fuzz: {len(seeds)} sequences x {args.steps} steps, "
          f"seeds {seeds[0]}..{seeds[-1]}, {args.jobs} jobs, mock only")
    started = time.time()
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for result in pool.map(lambda s: run_seed(s, args), seeds):
            results.append(result)
            if not result["ok"]:
                print(f"  FAIL seed={result['seed']} {result['shape']} "
                      f"tabs={result['tabs']} rc={result['rc']}: "
                      f"{result['detail']}")
                print(f"       replay: scripts/tab_fuzz.py --seeds "
                      f"{result['seed']} --steps {args.steps}")
                print(f"       log: {result['log']}")
            elif not args.keep:
                shutil.rmtree(Path(result["log"]).parent, ignore_errors=True)
    failed = [r for r in results if not r["ok"]]
    shapes = {}
    for r in results:
        shapes[r["shape"]] = shapes.get(r["shape"], 0) + 1
    print(f"  shapes: " + ", ".join(f"{k}={v}" for k, v in sorted(shapes.items())))
    print(f"tab fuzz: {len(results) - len(failed)}/{len(results)} clean in "
          f"{time.time() - started:.0f}s "
          f"({len(results) * args.steps} moves)")
    # The first three failures that HAVE a stack: a run whose first
    # failures are UBSan lines must not swallow a later ASan report.
    shown = 0
    for result in failed:
        if shown == 3:
            break
        stack = symbolize(result, args.exe, args.out)
        if stack:
            print(f"  seed={result['seed']} stack:\n{stack}")
            shown += 1
    if failed:
        print("failed seeds: " + " ".join(str(r["seed"]) for r in failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
