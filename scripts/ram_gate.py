#!/usr/bin/env python3
"""The RAM gate: the measured window, in megabytes, with ceilings.

    scripts/ram_gate.py            # run the fixture and judge it
    scripts/ram_gate.py --report   # the same numbers, no verdict
    scripts/ram_gate.py --selftest # prove a ceiling can go red

The fixture is the interactive soak's, because that gate already carries
the measured shape: 3,606 sessions (499 active, the rest archived, plus
children), 3,592 search digests totalling about 246 MB on disk, and the
reference's nested layout at 1710x1074 -- a row split, a selected
Multiplex whose cells carry four and five tabs, twenty panels in the tree
and fifty in the closed stack. Three changes make it a RAM fixture rather
than a crash fixture. The backdrop is lava. The three transcripts the
layout actually shows are long ones, and the script loads their older
messages the way scrolling to the top does, so the panes hold whole
transcripts rather than the forty-row windows a launch lands on. Then it
waits for the search index to drain its queue and runs a broad content
search, because an index nobody has queried hasn't paid for its snippets.

The ceilings are in MiB and they're strict: a holder that grows past one
fails here, not in a report somebody may read. Phys footprint is the
headline -- it's what the system charges the process, GPU included --
and the accounted columns beside it say whose bytes moved. vmmap runs
against the live process before it exits, so the dirty private regions
are on the record next to the app's own accounting.

Headless on purpose. The offscreen target is the window's size and the
lava field, catalog, transcripts and index are the app's own; what a real
window would add is the window server's drawables, which aren't this
app's to cut and would make the ceiling depend on the display.
"""

import argparse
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
import click_sweep_gate as cs  # noqa: E402
import interactive_soak_gate as iso  # noqa: E402

EXE = ROOT / "output" / "hanabi_uitest.exe"
MIB = 1024 * 1024

# Ceilings in MiB, set from the measured after numbers in docs/perf/RAM.md
# with room for allocator and driver variance, not for a holder to double.
CEILINGS = {
    # Phys includes the Metal driver's fixed graphics ledger (about
    # 270 MiB on this Mac for any process that draws once), so its
    # ceiling is looser than the heap's by exactly that floor.
    "phys": 395,
    "rss": 150,
    "heap": 88,
    "gpu": 56,
    "search": 32,
    "catalog": 3,
    "visible": 4,
    "cache": 1,
}

SCRIPT = """
wait_frames 40
soak_wait_index
soak_load_older
wait_frames 60
click_ui sb_search
wait_frames 6
type "quota"
wait_frames 30
click_ui sb_search_clear
wait_frames 20
soak_ram settled
soak_hold_file {release}
soak_ram after_vmmap
"""


def run(out, digests=True, hold=True):
    home = out / "home"
    if home.exists():
        shutil.rmtree(home)
    support = home / "Library/Application Support/hanabi"
    support.mkdir(parents=True)
    (home / "cache").mkdir()
    digest_dir = out / "digests"
    if digests:
        if not (digest_dir / "search_digests.log").exists():
            iso.make_digests(digest_dir)
        for path in digest_dir.iterdir():
            os.link(path, home / "cache" / path.name)
    settings = cs.settings("sidebar")
    settings.update({"window_width": 1710, "window_height": 1074,
                     "open_tabs": [], "active_tab": "",
                     "sidebar_collapsed": False, "sidebar_width": 283,
                     "background": "lava"})
    (support / "settings.json").write_text(json.dumps(settings))
    # The soak's twenty panels, with long transcripts where the tree
    # actually shows one: the second cell's selection is the big fixture,
    # and the other two visible panes take sixty-turn threads. The other
    # seventeen panels are tabs nobody selected.
    active = [f"s{k}" for k in cs.ACTIVE]
    panels = ["t2"] + [active[i] for i in range(20, 420, 20)][:19]
    panels[3], panels[4], panels[16] = "rbig", "s0", "s187"
    (home / "layout.json").write_text(json.dumps(iso.layout(panels, False)))
    release = home / "release"
    script = SCRIPT.format(release=release if hold else home / "pre-released")
    if not hold:
        (home / "pre-released").write_text("")
    (home / "ram.e2e").write_text(script)
    env = dict(os.environ)
    env.update(cs.fixture_env("sidebar", home))
    env.update({"HANABI_LAYOUT_FILE": str(home / "layout.json"),
                "HANABI_WIN_W": "1710", "HANABI_WIN_H": "1074",
                "HANABI_E2E_RENDER_EVERY_FRAME": "1",
                "HANABI_E2E_TIMEOUT_SECONDS": "3600"})
    env.pop("HANABI_E2E_WINDOWED", None)
    log = home / "log.txt"
    vmmap = ""
    started = time.time()
    with open(log, "wb") as sink:
        proc = subprocess.Popen([str(EXE), "--e2e", str(home / "ram.e2e")],
                                cwd=ROOT, env=env, stdout=sink,
                                stderr=subprocess.STDOUT)
        if hold:
            deadline = time.time() + 600
            while time.time() < deadline and proc.poll() is None:
                if "[ram] ready" in log.read_text(errors="replace"):
                    break
                time.sleep(0.2)
            if proc.poll() is None:
                try:
                    done = subprocess.run(["vmmap", "-summary", str(proc.pid)],
                                          capture_output=True, text=True, timeout=10)
                    vmmap = done.stdout + done.stderr
                except subprocess.TimeoutExpired:
                    vmmap = "vmmap didn't answer in 10s; [ram-vm] rows are the in-process walk\n"
                (home / "vmmap.txt").write_text(vmmap)
                release.write_text("")
        rc = proc.wait(timeout=600)
    text = log.read_text(errors="replace")
    marks = {}
    for line in text.splitlines():
        if line.startswith("[ram] label="):
            fields = dict(p.split("=", 1) for p in line.split()[1:])
            marks[fields["label"]] = {
                k: (v if k == "label" else int(v)) for k, v in fields.items()}
    return {"rc": rc, "seconds": time.time() - started, "marks": marks,
            "text": text, "vmmap": vmmap, "log": log}


def vmmap_rows(text):
    """The writable private regions worth naming, from vmmap -summary."""
    rows = []
    for line in text.splitlines():
        m = re.match(r"^(\S.*?\S)\s+([\d.]+)([KMG])\s+([\d.]+)([KMG])\s+"
                     r"([\d.]+)([KMG])\s+([\d.]+)([KMG])\s+", line)
        if not m or "TOTAL" in line or "REGION" in line:
            continue
        scale = {"K": 1 / 1024, "M": 1, "G": 1024}
        dirty = float(m.group(6)) * scale[m.group(7)]
        if dirty >= 1:
            rows.append((m.group(1).strip(), dirty))
    return sorted(rows, key=lambda r: -r[1])[:12]


def judge(result, ceilings=CEILINGS):
    problems = []
    if result["rc"] != 0:
        problems.append(f"rc={result['rc']}")
    problems.extend(l.strip() for l in result["text"].splitlines()
                    if "E2E ERROR" in l or "[TIMEOUT]" in l)
    mark = result["marks"].get("settled")
    if mark is None:
        return problems + ["no settled RAM mark"]
    # The shape first. A RAM gate that quietly measured a small catalog
    # or an empty layout would pass every ceiling below for free.
    shape = {"sessions": 3606, "tabs": 20, "closed": 50, "held_panes": 3}
    for key, want in shape.items():
        if mark[key] != want:
            problems.append(f"{key}={mark[key]}, the fixture wants {want}")
    if mark["visible_messages"] < 4000:
        problems.append(f"visible transcripts hold {mark['visible_messages']} "
                        "messages; the long ones didn't load")
    if mark["search_content"] < 3500:
        problems.append(f"search holds content for {mark['search_content']} "
                        "conversations; coverage is part of the contract")
    if mark["search_queued"] < 3500:
        problems.append(f"only {mark['search_queued']} digests queued")
    for key, ceiling in ceilings.items():
        got = mark[key] / MIB
        if got > ceiling:
            problems.append(f"{key} {got:.1f} MiB is over its {ceiling} MiB ceiling")
    return problems


def report(result):
    mark = result["marks"].get("settled", {})
    if not mark:
        print(result["text"][-2000:])
        return
    print(f"  {mark['sessions']} sessions + {mark['children']} children, "
          f"{mark['tabs']} panels, {mark['held_panes']} transcripts held "
          f"({mark['visible_messages']} messages), lava, "
          f"{result['seconds']:.0f}s")
    for key in ("phys", "rss", "heap", "gpu", "gpu_ledger", "search",
                "search_text", "catalog", "child_catalog", "visible", "cache"):
        ceiling = CEILINGS.get(key)
        suffix = f"  (ceiling {ceiling})" if ceiling and ceiling < 1000 else ""
        print(f"    {key:14s} {mark[key] / MIB:8.1f} MiB{suffix}")
    print(f"    blocks {mark['blocks']}  search {mark['search_content']} content "
          f"of {mark['search_queued']} queued  cache {mark['cache_docs']} docs/"
          f"{mark['cache_messages']} messages (capacity {mark['cache_capacity']})")
    print(f"    mock seed {mark['seed_messages']} messages, "
          f"{mark['seed_text'] / MIB:.1f} MiB text, RSS delta "
          f"{mark['seed_rss_delta_kb'] / 1024:.1f} MiB")
    vm = {}
    for line in result["text"].splitlines():
        if line.startswith("[ram-vm] "):
            f = dict(p.split("=", 1) for p in line.split()[1:])
            vm[f["name"]] = f  # the later mark wins
    for f in sorted(vm.values(), key=lambda f: -int(f["dirty"]) - int(f["swapped"])):
        print(f"    vm {(int(f['dirty'])+int(f['swapped'])) / MIB:8.1f} MiB dirty+swapped  {f['name']} ({f['regions']} regions)")
    if result["vmmap"] and "didn't answer" in result["vmmap"]:
        print("    /usr/bin/vmmap didn't answer in 10s on this Mac; the vm rows above are the same Mach walk, in-process")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--report", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--no-digests", action="store_true")
    ap.add_argument("--no-hold", action="store_true")
    ap.add_argument("--out", type=Path, default=Path("/tmp/hanabi-ram-gate"))
    args = ap.parse_args()
    if not EXE.exists():
        print("ram gate: build the harness first", file=sys.stderr)
        return 2
    result = run(args.out, digests=not args.no_digests, hold=not args.no_hold)
    report(result)
    if args.selftest:
        # A ceiling under the measured value has to fail, or the gate is
        # a report with a stern tone.
        problems = judge(result, dict(CEILINGS, phys=1))
        ok = any("over its 1 MiB ceiling" in p for p in problems)
        print(f"ram gate selftest: {'PASS' if ok else 'FAIL ' + str(problems)}")
        return 0 if ok else 1
    if args.report:
        return 0 if result["rc"] == 0 and "settled" in result["marks"] else 1
    problems = judge(result)
    for p in problems:
        print(f"  FAIL {p}")
    print(f"ram gate: {'FAIL' if problems else 'PASS'} (log {result['log']})")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
