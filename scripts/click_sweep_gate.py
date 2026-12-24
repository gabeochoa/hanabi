#!/usr/bin/env python3
"""The click sweep: every reachable control, at a measured catalog's scale.

the owner, 2026-12-20: "filter buttons takes too long to open" and then "nestly
click every button and profile it and fix those." This is that sweep, kept.

Each scene in tests/perf/click_sweep/ drives the real app through the
scripted-UI harness and brackets one control at a time with perf_begin /
perf_end. util/click_sweep.h times the whole step -- the app's systems,
end_drawing, and the post-frame catalog and notification work -- because
the resize stall hid half its cost after frame_end() and a clock that
stopped at the frame would certify the same defect somewhere else. The
headless loop runs the shipping post_frame_work() when HANABI_CLICK_SWEEP
is set; it did not run it at all before this gate existed.

The headline for a control is its worst whole step in the window, in
thread CPU. A synthetic click is a press frame and a release frame and
whatever the loader lands a few frames later, and the stall a person
feels is the worst of those, not their average. Wall rides along in the
report, because a step blocked on a file is cheap in CPU and slow to a
person; it does not gate, because wall on a shared Mac measures the
machine (docs/perf/TRANSCRIPT.md entry 0).

The fixture is the measured shape from docs/real-user-e2e-catalog.md:
3,606 sessions, 499 active and 3,107 archived, a pin overlay of 1,088
entries with ten actually pinned, a hidden-name pattern in use, long
transcripts, and a 1709x1050 window. Mock only, private HOME per scene.

  scripts/click_sweep_gate.py [--scene NAME] [--runs N] [--report]
                              [--selftest] [--json PATH]

--report prints the table and exits 0 whatever it says, which is how the
before numbers were taken. Without it, a control over its ceiling fails.
--selftest plants 24 ms of CPU after the frame and requires the gate to
go red on it, with the cost in the post column. It also plants the two
counts typing used to pay -- a palette corpus rebuilt for a keystroke and
two search carves in one step -- because those costs sit well under the
16 ms bar on a quiet machine and a clock alone would let them come back.
"""

import argparse
import json
import os
import re
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / "output" / "hanabi_uitest.exe"
SCENES = ROOT / "tests" / "perf" / "click_sweep"

# 21 hand-written sessions (the big transcript among them) plus 3,585
# synthetic ones is 3,606; archiving 3,107 of the synthetic rows leaves
# exactly the 499 active the measurement found.
STRESS = 3585
ARCHIVED = 3107
OVERLAY = 1088
PINNED = 10

BAR_MS = 16.0
# Controls that cannot meet the bar yet, with what they cost and why.
# An entry here is not a looser gate: the report prints it as over the
# bar, and the ceiling is tight enough that it still goes red when the
# control gets worse. docs/perf/CLICKS.md carries the reasoning.
KNOWN_OVER = {}

STEP = re.compile(
    r"^\[click-sweep\] label=(?P<label>\S+) step=(?P<step>\d+) "
    r"cpu_ms=(?P<cpu>[\d.]+) wall_ms=(?P<wall>[\d.]+) "
    r"systems_ms=(?P<systems>[\d.]+) end_ms=(?P<end>[\d.]+) "
    r"post_ms=(?P<post>[\d.]+) pre_ms=(?P<pre>[\d.]+) "
    r"allocs=(?P<allocs>\d+) zones=(?P<zones>\S*)$"
)


def archived(k):
    return (k + 1) * ARCHIVED // STRESS > k * ARCHIVED // STRESS


ACTIVE = [k for k in range(STRESS) if not archived(k)]


def saved_views():
    views = [
        {"id": i, "name": n, "built_in": True}
        for i, n in [
            ("home", "Home"), ("settings", "Settings"), ("blocked", "Blocked"),
            ("review", "Review"), ("pinned", "Pinned"), ("archived", "Archived"),
            ("snoozed", "Snoozed"), ("automations", "Automations"),
            ("spaces", "Spaces"),
        ]
    ]
    # A shelf a person would actually keep: token filters, free text, an
    # archived scope, badges. The counts in the Saved views menu walk the
    # catalog once per view, so the number of views is part of the shape.
    user = [
        ("v-needs", "Needs me", "catalog", "any", "is:needs-me", "unread"),
        ("v-unread", "Unread", "catalog", "any", "is:unread", "unread"),
        ("v-running", "Running now", "catalog", "any", "is:running", "total"),
        ("v-shard", "Quota shard", "catalog", "any", "quota shard", "total"),
        ("v-ledger", "Ledger work", "catalog", "any", "ledger", "off"),
        ("v-links", "With links", "catalog", "any", "has:link", "off"),
        ("v-recent", "This week", "catalog", "any", "within:7d", "total"),
        ("v-old", "Old exports", "archived", "any", "export", "total"),
    ]
    for vid, name, scope, attention, query, badge in user:
        views.append({
            "id": vid, "name": name, "glyph": "sliders", "scope": scope,
            "attention": attention, "query": query, "built_in": False,
            "schema": 2, "badge": badge, "placement": "views",
            "also_filters_sidebar": True,
            **({"placement": "both"} if vid == "v-needs" else {}),
        })
    return views


def settings(scene):
    tabs = ["rbig", "s0", "s187", "t2", "s442", "t6", "s697"]
    s = {
        "window_width": 1709, "window_height": 1050,
        "open_tabs": tabs, "active_tab": "rbig", "theme": "dark",
        "background": "smoke", "text_scale": 0.9,
        "session_grouping": "status",
        "search_include_subagents": True,
        "search_include_archived": True,
        "search_content": True,
        "notifications_enabled": False,
        "restore_tabs": True,
        # The measured install has a hidden-name pattern in use, and a
        # custom pattern is the expensive one: the default is a prefix
        # test, anything else is a regex.
        "hide_sessions_matching": "^(hide-this-session-|machine_run_|scheduler-)",
        "saved_views": saved_views(),
        "starred": [f"s{k}" for k in ACTIVE[:PINNED]],
        # Years of reading. Every settings setter serialises the whole
        # file, so its size is part of what a click costs.
        "read_seq": {f"s{k}": 40 + k % 900 for k in range(STRESS)},
        "last_read": {f"s{k}": 1781520000 + k for k in range(0, STRESS, 2)},
        "archived": {f"s{k}": True for k in range(0, STRESS, 7) if archived(k)},
        "muted": [f"s{k}" for k in ACTIVE[20:60]],
        "tool_fold": {f"s{k}": 1 for k in range(0, STRESS, 11)},
        "session_theme": {f"s{k}": "dark" for k in ACTIVE[:12]},
    }
    if scene == "split":
        s["open_tabs"] = ["rbig", "s0", "s187", "t2"]
        s["active_tab"] = "s187"
        s["tab_layout"] = {
            "groups": [
                {"tabs": ["rbig", "s0"], "kept": [], "selected": "rbig"},
                {"tabs": ["s187", "t2"], "kept": [], "selected": "s187"},
            ],
            "active": "s187", "axis": "horizontal",
        }
    if scene == "backend":
        s["settings_pane"] = "connection"
    return s


def fixture_env(scene, home):
    pinned = [f"s{k}" for k in ACTIVE[:PINNED]]
    # The rest of the overlay: rows the server knows about and does not
    # pin, which is what makes the read big without making the sidebar big.
    known = [f"s{k}" for k in range(STRESS) if f"s{k}" not in pinned][: OVERLAY - PINNED]
    env = {
        "HOME": str(home),
        "HANABI_BACKEND": "mock",
        "HANABI_CONFIG": str(home / "no-config.json"),
        "HANABI_SETTINGS_JSON": str(home / "no-endpoints.json"),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_PASTEBOARD_NAME": f"hanabi-click-sweep-{scene}-{os.getpid()}",
        "HANABI_E2E_HEADLESS_ONLY": "1",
        "HANABI_CLICK_SWEEP": "1",
        # The scripts scroll the filter menu downward the same way the
        # ui tests do; without this the wheel goes the other way and
        # the menu's lower rows never arrive.
        "HANABI_INVERT_SCROLL": "1",
        "HANABI_PROF": "1",
        "HANABI_WIN_W": "1709", "HANABI_WIN_H": "1050",
        "TZ": "UTC", "HANABI_MOCK_NOW": "1781524800",
        "HANABI_STRESS_SESSIONS": str(STRESS),
        "HANABI_STRESS_ARCHIVED_COUNT": str(ARCHIVED),
        "HANABI_BIG_TRANSCRIPT": "1", "HANABI_BIG_TURNS": "500",
        "HANABI_BIG_EVENTS": "1",
        "HANABI_MOCK_WEB_FOLDERS": "1",
        "HANABI_MOCK_WEB_PINS": ",".join(pinned),
        "HANABI_MOCK_WEB_PINS_KNOWN": ",".join(known),
        "HANABI_MOCK_AUTOMATION": ",".join(f"s{k}" for k in ACTIVE[60:140]),
        "HANABI_FOLDER_DEMO": "1",
        "HANABI_CONTEXT_USAGE": "258937",
        "HANABI_CONTEXT_BUDGET_TOKENS": "800000",
    }
    if scene == "multiplex":
        env["HANABI_SHELL_DEMO"] = "multiplex"
        env["HANABI_OPEN"] = "t2"
    if scene == "backend":
        # The dummy endpoint the switching script already uses: a socket
        # on 127.0.0.1:9 that refuses at once. Never a real backend.
        env["HANABI_SETTINGS_JSON"] = str(
            ROOT / "tests" / "fixtures" / "backend" / "dummy.settings.json")
    return env


def run_scene(scene, extra_env=None, keep_log=None):
    script = SCENES / f"{scene}.e2e"
    with tempfile.TemporaryDirectory(prefix=f"hanabi-clicks-{scene}.") as tmp:
        home = Path(tmp)
        sup = home / "Library" / "Application Support" / "hanabi"
        sup.mkdir(parents=True)
        (sup / "settings.json").write_text(json.dumps(settings(scene)))
        env = dict(os.environ)
        env.update(fixture_env(scene, home))
        env.update(extra_env or {})
        try:
            done = subprocess.run(
                [str(EXE), "--e2e", str(script)], cwd=ROOT, env=env,
                capture_output=True, text=True, timeout=300)
            log, rc = done.stdout + done.stderr, done.returncode
        except subprocess.TimeoutExpired as e:
            log = (e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
            rc = -1
        if keep_log:
            Path(keep_log).write_text(log)
        steps = {}
        for line in log.splitlines():
            m = STEP.match(line.strip())
            if m:
                d = m.groupdict()
                steps.setdefault(d["label"], []).append({
                    "step": int(d["step"]), "cpu": float(d["cpu"]),
                    "wall": float(d["wall"]), "systems": float(d["systems"]),
                    "end": float(d["end"]), "post": float(d["post"]),
                    "pre": float(d["pre"]), "allocs": int(d["allocs"]),
                    "zones": d["zones"],
                })
        # The script's own assertions are what prove a click did the thing
        # the label claims, so a failing script is a failing gate whatever
        # the timings say.
        errors = [l for l in log.splitlines()
                  if "E2E ERROR" in l or "[TIMEOUT]" in l or "FAIL" in l][:12]
        return {"scene": scene, "rc": rc, "steps": steps, "errors": errors,
                "catalog": next((l for l in log.splitlines()
                                 if "mock seed" in l), "")}


def zone_calls(step, zone):
    for part in step["zones"].split(","):
        m = re.match(r"([\w.]+)=[\d.]+ms/(\d+)$", part)
        if m and m.group(1) == zone:
            return int(m.group(2))
    return 0


def count_failures(steps):
    """The work a keystroke may do, in counts rather than milliseconds.

    Typing into the palette scores a corpus the open already prepared, so
    a corpus rebuild in a typing step is the old query-in-the-cache-key
    defect back; the open has to show one, or an absent corpus in the
    typing steps could just mean the palette never opened. Typing into
    the search panel carves Home once -- a second collect in the step is
    the Archived carve that could only repeat Home's rows. Zones print
    the priciest 24, and a corpus rebuild or a carve at this fixture's
    scale is always among them, which the selftest's shapes assume too.
    """
    failures = []
    if "palette_open_cold" in steps:
        if not any(zone_calls(s, "palette.corpus")
                   for s in steps["palette_open_cold"]):
            failures.append("palette_open_cold: no palette.corpus in any "
                            "step, so the typing counts measured nothing")
        for label in ("palette_type_broad", "palette_type_more"):
            if label not in steps:
                continue
            if not any(zone_calls(s, "palette.rank") for s in steps[label]):
                failures.append(f"{label}: no palette.rank in any step, so "
                                "the typing counts measured nothing")
            if any(zone_calls(s, "palette.corpus") for s in steps[label]):
                failures.append(f"{label}: the palette rebuilt its corpus "
                                "for a keystroke")
    if "search_panel_type" in steps:
        collects = [zone_calls(s, "sidebar.collect")
                    for s in steps["search_panel_type"]]
        cold = [zone_calls(s, "sidebar.cold_scan")
                for s in steps["search_panel_type"]]
        if max(collects, default=0) == 0:
            failures.append("search_panel_type: no sidebar.collect in any "
                            "step, so the carve count measured nothing")
        elif max(collects) > 1 or max(cold, default=0) > 1:
            failures.append(
                f"search_panel_type: {max(collects)} carves and "
                f"{max(cold, default=0)} cold scans in one step; typing "
                "pays one of each")
    return failures


def summarise(runs):
    """label -> the median run's worst step, plus every run's worst CPU."""
    labels = []
    for run in runs:
        for label in run["steps"]:
            if label not in labels:
                labels.append(label)
    out = {}
    for label in labels:
        worsts = []
        for run in runs:
            if label in run["steps"]:
                worsts.append(max(run["steps"][label], key=lambda s: s["cpu"]))
        if not worsts:
            continue
        worsts.sort(key=lambda s: s["cpu"])
        median = worsts[len(worsts) // 2]
        out[label] = dict(median, runs=[round(w["cpu"], 2) for w in worsts],
                          steps=len(next(r["steps"][label] for r in runs
                                         if label in r["steps"])))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scene", action="append")
    ap.add_argument("--runs", type=int, default=1)
    ap.add_argument("--report", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--json")
    ap.add_argument("--keep-log")
    a = ap.parse_args()

    if not EXE.exists():
        print(f"click-sweep: {EXE} not found -- run 'zig build uitest-build'", file=sys.stderr)
        return 2

    if a.selftest:
        # The counts as the sweep recorded them before the fixes, planted
        # in steps shaped like the real ones. The gate has to reject each
        # defect on its own and accept the shapes the fixes left.
        step = lambda zones: {"zones": zones}
        good = {
            "palette_open_cold": [step("palette.corpus=1.90ms/1,palette.rank=0.12ms/1")],
            "palette_type_broad": [step("palette.rank=0.54ms/1")],
            "palette_type_more": [step("palette.rank=0.37ms/1")],
            "search_panel_type": [step("sidebar.collect=2.07ms/1,sidebar.cold_scan=1.29ms/1")],
        }
        planted = [
            ("a corpus rebuilt for a keystroke",
             dict(good, palette_type_broad=[
                 step("palette.corpus=1.90ms/1,palette.rank=0.54ms/1")])),
            ("a palette that never built a corpus",
             dict(good, palette_open_cold=[step("system.palette=0.06ms/1")])),
            ("two carves for one search keystroke",
             dict(good, search_panel_type=[
                 step("sidebar.collect=3.27ms/2,sidebar.cold_scan=2.44ms/2")])),
            ("a search panel that never carved",
             dict(good, search_panel_type=[step("system.main_pane=0.30ms/1")])),
        ]
        if count_failures(good):
            print(f"selftest FAILED: the count gate rejects the fixed "
                  f"shapes: {count_failures(good)}", file=sys.stderr)
            return 1
        for name, shapes in planted:
            if not count_failures(shapes):
                print(f"selftest FAILED: the count gate accepts {name}",
                      file=sys.stderr)
                return 1
        print("selftest: the count gate goes red on a keystroke's corpus "
              "rebuild and on two carves, and on fixtures that did neither")
        run = run_scene("sidebar", {"HANABI_CLICK_SWEEP_PLANT_MS": "24"})
        table = summarise([run])
        if not table:
            print("selftest: the planted run measured nothing", file=sys.stderr)
            return 1
        over = {k: v for k, v in table.items() if v["cpu"] > BAR_MS}
        post = max(v["post"] for v in table.values())
        print(f"selftest: planted 24 ms after the frame -> {len(over)} of "
              f"{len(table)} controls over {BAR_MS:.0f} ms, worst post {post:.1f} ms")
        if len(over) != len(table) or post < 20.0:
            print("selftest FAILED: the clock does not cover the post-frame work",
                  file=sys.stderr)
            return 1
        print("selftest: the gate goes red on post-frame work")
        return 0

    scenes = a.scene or sorted(p.stem for p in SCENES.glob("*.e2e"))
    table, failures, all_steps = {}, [], {}
    for scene in scenes:
        runs = []
        for i in range(a.runs):
            log = f"{a.keep_log}.{scene}.{i}" if a.keep_log else None
            run = run_scene(scene, keep_log=log)
            runs.append(run)
            if run["rc"] != 0:
                failures.append(f"{scene}: script rc={run['rc']}")
                failures.extend("    " + e for e in run["errors"])
            if not run["steps"]:
                failures.append(f"{scene}: measured no controls")
        for run in runs:
            for label, steps in run["steps"].items():
                all_steps.setdefault(label, []).extend(steps)
        print(f"=== {scene}  {runs[0]['catalog'].strip()}")
        scene_table = summarise(runs)
        for label, v in scene_table.items():
            if label in table:
                failures.append(f"{label}: measured in two scenes")
            table[label] = dict(v, scene=scene)
            mark = "  OVER" if v["cpu"] > BAR_MS else ""
            print(f"  {label:<38} {v['cpu']:7.2f} ms cpu  "
                  f"sys {v['systems']:6.2f} end {v['end']:5.2f} post {v['post']:5.2f}  "
                  f"wall {v['wall']:7.2f}  allocs {v['allocs']:6d}  "
                  f"step {v['step']}/{v['steps']}{mark}")
            if v["cpu"] > 8.0:
                print(f"      {v['zones']}")

    if a.json:
        Path(a.json).write_text(json.dumps(table, indent=1, sort_keys=True))

    failures.extend(count_failures(all_steps))
    over = {k: v for k, v in table.items() if v["cpu"] > BAR_MS}
    print(f"\n{len(table)} controls, {len(over)} over {BAR_MS:.0f} ms"
          + ("" if not over else ": " + ", ".join(
              f"{k} {v['cpu']:.1f}" for k, v in sorted(
                  over.items(), key=lambda kv: -kv[1]['cpu']))))
    for f in failures:
        print("FAIL " + f, file=sys.stderr)
    if a.report:
        return 1 if failures else 0
    red = []
    for label, v in table.items():
        ceiling, why = KNOWN_OVER.get(label, (BAR_MS, ""))
        if v["cpu"] > ceiling:
            red.append(f"{label}: {v['cpu']:.2f} ms over its {ceiling:.0f} ms ceiling"
                       + (f" ({why})" if why else ""))
    for r in red:
        print("FAIL " + r, file=sys.stderr)
    return 1 if failures or red else 0


if __name__ == "__main__":
    sys.exit(main())
