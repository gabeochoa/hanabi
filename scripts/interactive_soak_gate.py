#!/usr/bin/env python3
"""The interactive soak: the pre-push gate for a used app, not a young one.

    scripts/interactive_soak_gate.py              # build sanitized, run it all
    scripts/interactive_soak_gate.py --threads 40 # a development run
    scripts/build_sanitized.py interactive-soak-gate

Every other gate measures a process that has done one kind of work. The crash
this was written for needed a sequence: a real catalog and its cached search
digests, the reference's layout shape with a hidden Multiplex and a full
closed stack, Settings opened and closed until a pane came back from the
transcript cache's shorter tail, and then a frame that read last frame's
geometry. No single-screen test could have reached it.

So this gate uses the app. Two arms start from that layout at the measured
catalog's scale, one with the sidebar collapsed and one expanded, and each
one cycles Settings, drags the window and every divider continuously, folds
the sidebar, drags and scrolls tabs, types in the inputs it can reach, drops
files, walks every theme and backdrop, then opens every thread and special
tab, switches through all of them rendering real frames, and closes
everything down to zero. The click sweep's scenes run beside them under the
same sanitizers, because those scenes already name every reachable button
and filter and a second list would drift from the first.

AddressSanitizer's quarantine is off. Quarantined memory kept the stale
transcript readable long enough to hide the original crash in most runs;
with it off, freed memory gets reused the way the shipping allocator reuses
it, and resident memory at the end means something again. The gate compares
that end against the baseline taken after the index finished reading, so a
tab lifecycle that keeps what it opened fails even when nothing crashes.

Mock backend only, headless only, one isolated home per arm. The dummy
backend-switch scene is left to the click sweep, since this gate does not
dial anything at all.
"""

import argparse
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import click_sweep_gate as cs  # noqa: E402  (the measured fixture, shared)

EXE = ROOT / "output" / "hanabi_uitest.exe"
DIGEST_BYTES = 245_887_606   # 3,592 digests, as measured on the real cache
DIGESTS = 3592
SCENES = ["multiplex", "popovers", "settings", "sidebar", "split", "tabs"]
SANITIZER = re.compile(
    r"AddressSanitizer|UndefinedBehaviorSanitizer|runtime error:|"
    r"uncaught exception|bad_alloc|length_error|\[alloc\] (?:refused|trap)")


def layout(threads, collapsed):
    """The reference's measured shape, with mock ids in the panels.

    One 1710x1074 window, a row split at .56/.44, seven tabs on the left
    with a selected Multiplex first (its cells carry four and five tabs)
    and five on the right. The closed stack sits at its cap of fifty and
    names Settings ten times, the window's panels have no item records, and
    forty-eight item records name nothing in the tree. Those last facts are
    not tidiness: they are what the importer actually met, and a fixture
    that cleaned them up would test a file nobody has.
    """
    n = 0

    def panel(item):
        nonlocal n
        n += 1
        return {"type": "panel", "id": f"p{n:02d}", "item": item}

    def tabs(tid, children, selected):
        return {"type": "tabs", "id": tid,
                "selected": children[selected]["id"], "children": children}

    cells1 = [panel(t) for t in threads[:4]]
    cells2 = [panel(t) for t in threads[4:9]]
    beside = [panel(t) for t in threads[9:15]]
    right = [panel(t) for t in threads[15:20]]
    group = {"type": "group", "id": "g1", "name": "ah",
             "lastFocus": cells2[0]["id"],
             "child": {"type": "split", "id": "sp2", "axis": "row",
                       "sizes": [0.4685661788513864, 0.5314338211486136],
                       "children": [tabs("tb2", cells1, 3),
                                    tabs("tb3", cells2, 0)]}}
    root = {"type": "split", "id": "sp1", "axis": "row",
            "sizes": [0.5614252531213936, 0.4385747468786064],
            "children": [tabs("tb1", [group] + beside, 0),
                         tabs("tb4", right, 1)]}
    items = {}
    for i in range(47):
        key = f"unreferenced-{i}"
        items[key] = {"kind": "session", "session": key,
                      **({"theme": "dark"} if i < 13 else {})}
    items.update({
        "other:agenttree": {"kind": "unknown", "key": "other:agenttree"},
        "other:automations": {"kind": "automations"},
        "other:birdwatch": {"kind": "birdwatch"},
        "other:calendar": {"kind": "calendar"},
        "other:emptycell?q=cell1": {"kind": "emptyCell", "uuid": "cell1"},
        "other:metachat?q=room1": {"kind": "metachat", "room": "room1",
                                   "theme": "dark"},
        "other:metachat?q=room2": {"kind": "metachat", "room": "room2"},
        "other:metachatview?q=home": {"kind": "metachatView", "view": "home"},
        "other:new": {"kind": "unknown", "key": "other:new"},
        "other:settings": {"kind": "settings", "title": "Settings"},
        "other:spaces": {"kind": "spaces"},
        "new:a1": {"kind": "new", "uuid": "a1"},
        "new:a2": {"kind": "new", "uuid": "a2"},
    })
    kinds = ("settings settings unknown1 MISS settings unknown2 chat1 chat1 "
             "settings birdwatch settings birdwatch settings calendar "
             "automations MISS MISS MISS MISS MISS MISS MISS MISS MISS settings "
             "MISS new1 settings chat1 chatview birdwatch chat1 settings "
             "settings spaces chat1 MISS MISS MISS new2 chat1 chat1 empty "
             "chatview MISS MISS MISS MISS MISS MISS").split()
    keys = {"settings": "other:settings", "unknown1": "other:agenttree",
            "unknown2": "other:new", "chat1": "other:metachat?q=room1",
            "birdwatch": "other:birdwatch", "calendar": "other:calendar",
            "automations": "other:automations", "new1": "new:a1",
            "new2": "new:a2", "chatview": "other:metachatview?q=home",
            "spaces": "other:spaces", "empty": "other:emptycell?q=cell1"}
    closed, missing = [], 0
    for i, kind in enumerate(kinds):
        if kind == "MISS":
            item = threads[0] if missing == 0 else f"s{cs.ACTIVE[100 + missing]}"
            missing += 1
        else:
            item = keys[kind]
        node = {"type": "panel", "id": f"cp{i:02d}", "item": item}
        if i in (40, 42, 47):
            node = tabs(f"ct{i}", [node], 0)
        closed.append({
            "id": f"c{i:02d}", "closedAt": "2026-12-20T00:00:00Z", "node": node,
            "from": {"window": "w1", "parent": "tb1" if i % 2 else "tb4",
                     "index": i % 7, "ancestors": ["w1", "sp1"],
                     "splitExtras": {}}})
    document = {
        "schema": "someone.layout", "version": 1,
        "settings": {"allowDuplicateItems": False, "closedCap": 50,
                     "maxDepth": 36, "minFraction": 0.1},
        "sidebar": {"sections": [{"id": x, "kind": x}
                                 for x in ("pinned", "groups", "recents")]},
        "items": items, "closed": closed,
        "windows": [{"type": "group", "id": "w1",
                     "window": {"focus": cells2[0]["id"],
                                "frame": [0, 0, 1710, 1074], "sidebar": True},
                     "child": root}]}
    return {"layout_document": document,
            "settings": {"sidebarCollapsed": collapsed, "sidebarWidth": 283}}


def make_digests(cache):
    """The cached search corpus at its measured size.

    The catalog alone is not the shape that crashed: the index reads these
    digests eight a frame for the first several seconds, so every click in
    that window lands beside whatever the index is admitting. Line lengths
    and session sizes vary the way transcripts do, with tool output carrying
    the long lines, and the vocabulary stays small enough that the token
    sets resemble prose rather than random numbers.
    """
    cache.mkdir(parents=True, exist_ok=True)
    ids = ([f"s{k}" for k in range(cs.STRESS)] +
           ["t1", "t2", "t3", "t4", "t5", "t6", "rbig"])[:DIGESTS]
    weights = []
    for i in range(len(ids)):
        w = 1 + (i * 37 % 13)
        if i % 17 == 0:
            w *= 8
        if i % 101 == 0:
            w *= 5
        weights.append(w)
    scale = DIGEST_BYTES / sum(weights)
    words = ("quota shard retry queue ledger worker export cohort cache frame "
             "transcript search index settings sidebar thread message tool "
             "result parser branch review launch metric session window tab "
             "pane layout theme composer draft attachment").split()
    vocab = [f"{w}{n}" for w in words for n in range(60)]
    total, manifest = 0, []
    for i, sid in enumerate(ids):
        want, lines, got, j = int(weights[i] * scale), [], 0, 0
        while got < want:
            if j % 9 == 8:
                size = min(want - got, 30000 + (i * 7919 + j * 104729) % 170000)
                kind = "tool"
            else:
                size = min(want - got, 350 + (i * 31 + j * 17) % 900)
                kind = ("you", "agent", "tool", "status")[j % 4]
            body, made, x = [], 0, i * 2654435761 + j * 40503 + 1
            while made < size:
                x = (x * 1103515245 + 12345) & 0x7FFFFFFF
                word = vocab[x % len(vocab)]
                body.append(word)
                made += len(word) + 1
            line = f"\x1f{kind}\x1f{sid}m{j}\x1f{' '.join(body)[:size]}\n"
            lines.append(line)
            got += len(line)
            j += 1
        data = "".join(lines)
        (cache / f"search_{sid}.txt").write_text(data)
        total += len(data)
        manifest.append(json.dumps({"id": sid, "cursor": 9999, "head": 9999}))
    (cache / "search_digests.log").write_text("\n".join(manifest) + "\n")
    return total


def script(threads):
    cycles = ""
    for _ in range(6):
        cycles += ('key CMD+COMMA\nwait_frames 12\n'
                   'expect_text "Tab: Settings, active"\n'
                   'click_ui tab_close\nwait_frames 12\n')
    return f"""
wait_frames 40
soak_wait_index
soak_mark baseline
{cycles}soak_mark settings-cycles
soak_motion
soak_mark motion
soak_inputs 1
key CMD+F
wait_frames 8
soak_inputs 1 find_input
key ESCAPE
wait_frames 6
key CMD+K
wait_frames 8
soak_inputs 1 palette_input
key ESCAPE
wait_frames 6
key CMD+N
wait_frames 10
soak_inputs 1 new_thread_name
key ESCAPE
wait_frames 6
key ESCAPE
wait_frames 10
soak_drop tests/fixtures/attachments/sample.png
soak_drop tests/fixtures/attachments/sample.md
soak_drop tests/fixtures/attachments/sample.txt
soak_drop tests/fixtures/attachments/sample.pdf
soak_drop tests/fixtures/attachments/sample.zip
wait_frames 16
soak_mark drops
key CMD+COMMA
wait_frames 16
assert_ui settings_panel hidden=false
soak_click_prefix settings_palette_ 30 settings_palette_row
soak_click_prefix settings_background_ 12 settings_background_row settings_background_dim settings_background_colour settings_background_photo settings_background_note
soak_mark appearance
soak_inputs 1 settings_search
key ESCAPE
wait_frames 6
click_ui tab_close
wait_frames 12
soak_tabs {threads}
soak_mark end
"""


def sanitized():
    done = subprocess.run(["otool", "-L", str(EXE)], capture_output=True, text=True)
    return "libclang_rt.asan" in done.stdout


def marks(text):
    out = {}
    for line in text.splitlines():
        if line.startswith("[soak-mark] "):
            fields = dict(p.split("=", 1) for p in line.split()[1:])
            out[fields["label"]] = {k: (v if k == "label" else int(v))
                                    for k, v in fields.items()}
    return out


def run_arm(name, collapsed, out, digests, threads, timeout):
    home = out / name
    if home.exists():
        shutil.rmtree(home)
    support = home / "Library/Application Support/hanabi"
    support.mkdir(parents=True)
    (home / "cache").mkdir()
    for path in digests.iterdir():
        os.link(path, home / "cache" / path.name)
    settings = cs.settings("sidebar")
    settings.update({"window_width": 1710, "window_height": 1074,
                     "open_tabs": [], "active_tab": "",
                     "sidebar_collapsed": collapsed, "sidebar_width": 283,
                     "settings_pane": "appearance"})
    (support / "settings.json").write_text(json.dumps(settings))
    active = [f"s{k}" for k in cs.ACTIVE]
    panels = ["rbig", "t2"] + [active[i] for i in range(0, 360, 20)][:18]
    (home / "layout.json").write_text(json.dumps(layout(panels, collapsed)))
    (home / "soak.e2e").write_text(script(threads))
    env = dict(os.environ)
    env.update(cs.fixture_env("sidebar", home))
    env.update({
        "HANABI_LAYOUT_FILE": str(home / "layout.json"),
        "HANABI_WIN_W": "1710", "HANABI_WIN_H": "1074",
        "HANABI_E2E_RENDER_EVERY_FRAME": "1",
        "HANABI_E2E_TIMEOUT_SECONDS": "3600",
        # One absurd request stops the run with its size and caller, rather
        # than leaving a bad_alloc nobody can tell from exhaustion.
        "HANABI_ALLOC_TRAP_BYTES": str(1024 * 1024 * 1024),
        "ASAN_OPTIONS": "abort_on_error=1:symbolize=0:allocator_may_return_null=1:quarantine_size_mb=0",
        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=0",
    })
    env.pop("HANABI_E2E_WINDOWED", None)
    log = home / "log.txt"
    started = time.time()
    with open(log, "wb") as sink:
        try:
            done = subprocess.run([str(EXE), "--e2e", str(home / "soak.e2e")],
                                  cwd=ROOT, env=env, stdout=sink,
                                  stderr=subprocess.STDOUT, timeout=timeout)
            rc = done.returncode
        except subprocess.TimeoutExpired:
            rc = "timeout"
    return {"name": name, "rc": rc, "seconds": round(time.time() - started, 1),
            "log": log, "text": log.read_text(errors="replace")}


def run_scene(scene, out):
    log = out / f"scene-{scene}.log"
    run = cs.run_scene(scene, {
        "HANABI_E2E_TIMEOUT_SECONDS": "3600",
        "HANABI_E2E_RENDER_EVERY_FRAME": "1",
        "HANABI_ALLOC_TRAP_BYTES": str(1024 * 1024 * 1024),
        "ASAN_OPTIONS": "abort_on_error=1:symbolize=0:allocator_may_return_null=1:quarantine_size_mb=0",
        "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=0",
    }, keep_log=log)
    return {"name": f"scene-{scene}", "rc": run["rc"], "seconds": 0,
            "log": log, "text": log.read_text(errors="replace") if log.exists() else "",
            "controls": len(run["steps"]), "errors": run["errors"]}


def judge(result, threads):
    problems = []
    text = result["text"]
    if result["rc"] != 0:
        problems.append(f"rc={result['rc']}")
    bad = SANITIZER.search(text)
    if bad:
        problems.append(bad.group(0))
    problems.extend(line.strip() for line in text.splitlines()
                    if "E2E ERROR" in line or "[TIMEOUT]" in line)
    if "[PASS]" not in text and "scene-" not in result["name"]:
        problems.append("the script never passed")
    if "scene-" in result["name"]:
        if not result.get("controls"):
            problems.append("measured no controls")
        return problems
    found = marks(text)
    for label in ("baseline", "settings-cycles", "motion", "drops",
                  "appearance", "all-open", "all-switched", "zero-tabs", "end"):
        if label not in found:
            problems.append(f"no {label} mark")
    if problems:
        return problems
    base, opened, end = found["baseline"], found["all-open"], found["zero-tabs"]
    want = threads if threads != "all" else base["sessions"]
    if opened["tabs"] < int(want):
        problems.append(f"only {opened['tabs']} tabs stood open")
    if end["tabs"] != 0:
        problems.append(f"{end['tabs']} tabs remained")
    # Memory returning cleanly, with room for the caches a used app keeps.
    # The catalog and search index are in both marks; what may not stay is a
    # share of what opening everything cost.
    growth = opened["rss_kb"] - base["rss_kb"]
    kept = end["rss_kb"] - base["rss_kb"]
    room = max(96 * 1024, growth // 4)
    if kept > room:
        problems.append(f"resident memory kept {kept} KB of {growth} KB "
                        f"(room {room} KB)")
    if end["cache"] > 5 or end["live"] > 5:
        problems.append(f"holders stayed open: cache={end['cache']} live={end['live']}")
    if end["index_accounted"] > 256 * 1024 * 1024:
        problems.append("the search index passed its byte ceiling")
    result.update({"marks": found, "growth_kb": growth, "kept_kb": kept})
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--threads", default="all",
                    help="threads per arm (default: the whole catalog)")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--timeout", type=int, default=7200)
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--arms-only", action="store_true")
    ap.add_argument("--arm", choices=("collapsed", "expanded"))
    ap.add_argument("--out", type=Path, default=Path("/tmp/hanabi-interactive-soak"))
    args = ap.parse_args()

    if not args.no_build:
        built = subprocess.run([str(ROOT / "scripts/build_sanitized.py"),
                                "uitest-build"], cwd=ROOT)
        if built.returncode != 0:
            return built.returncode
    if not EXE.exists() or not sanitized():
        print("interactive soak: the harness is not sanitized. Run "
              "scripts/interactive_soak_gate.py, or "
              "scripts/build_sanitized.py interactive-soak-gate.",
              file=sys.stderr)
        return 2
    args.out.mkdir(parents=True, exist_ok=True)
    digests = args.out / "digests"
    if not (digests / "search_digests.log").exists():
        started = time.time()
        made = make_digests(digests)
        print(f"interactive soak: {DIGESTS} digests, {made} bytes, "
              f"in {time.time() - started:.0f}s")
    jobs = [("collapsed", lambda: run_arm("collapsed", True, args.out, digests,
                                          args.threads, args.timeout)),
            ("expanded", lambda: run_arm("expanded", False, args.out, digests,
                                         args.threads, args.timeout))]
    if args.arm:
        jobs = [job for job in jobs if job[0] == args.arm]
    if not args.arms_only and not args.arm:
        jobs += [(f"scene-{s}", lambda s=s: run_scene(s, args.out)) for s in SCENES]
    print(f"interactive soak: {len(jobs)} runs, {args.jobs} jobs, mock only, "
          f"ASan+UBSan, quarantine off")
    started = time.time()
    failed = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for result in pool.map(lambda job: job[1](), jobs):
            problems = judge(result, args.threads)
            detail = ""
            if "marks" in result:
                m = result["marks"]
                detail = (f" tabs {m['baseline']['tabs']}->{m['all-open']['tabs']}->0 "
                          f"rss {m['baseline']['rss_kb']}->{m['all-open']['rss_kb']}"
                          f"->{m['zero-tabs']['rss_kb']} KB "
                          f"index {m['zero-tabs']['index_accounted']} B")
            elif result.get("controls"):
                detail = f" controls={result['controls']}"
            print(f"  {'FAIL' if problems else 'ok  '} {result['name']} "
                  f"{result['seconds']}s{detail}")
            for problem in problems:
                print(f"       {problem}")
            if problems:
                print(f"       log: {result['log']}")
                failed.append(result["name"])
            for line in result["text"].splitlines():
                if line.startswith(("[soak] motion", "[soak] clicked",
                                    "[soak] inputs", "[soak] tabs")):
                    print(f"       {line}")
    print(f"interactive soak: {'FAIL ' + ', '.join(failed) if failed else 'PASS'} "
          f"in {time.time() - started:.0f}s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
