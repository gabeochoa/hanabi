#!/usr/bin/env python3
"""The common jobs, measured the same way before and after a change.

One run covers what a person actually waits for: a cold launch, tab
switches, a long scroll, streaming tokens, palette and sidebar
keystrokes, a split, a resize drag, and composer typing. The click
sweep's fixture and whole-step clock do most of it (3,606 sessions,
long transcripts, a populated settings file); this adds the scenes that
sweep doesn't have -- tokens arriving one a frame into a long reply,
and keystrokes into a short and a long draft -- plus the soak arms,
whose per-frame tail is the honest scroll and resize number, and
repeated launches.

Thread CPU is the headline everywhere except launch, for the reason
docs/perf/TRANSCRIPT.md gives: wall clock on a shared Mac measures the
neighbours. Zones ride along because a whole frame can't double when
the library's layout and render are most of it, and the zone is what
says whether the job itself moved.

  scripts/common_jobs_bench.py [--exe PATH] [--uitest PATH] [--runs N]
                               [--only clicks,custom,soak,launch]
                               [--json PATH]

Interleave two binaries by calling this once per binary per round
under whatever core lock the machine has; a single back-to-back pair
on a shared box is an anecdote.
"""

import argparse
import json
import os
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import click_sweep_gate as cs  # noqa: E402

LABELS = [
    "idle_frame", "tab_switch_cold_long", "tab_switch_cold_long_2",
    "tab_switch_warm_big", "tab_switch_warm", "sidebar_row_open_cold",
    "transcript_scroll", "find_type", "palette_open_cold",
    "palette_type_broad", "palette_type_more", "search_panel_type",
    "search_type_broad", "search_type_more", "search_operator",
    "filter_sort_oldest", "filter_group_folder", "filter_automations_on",
    "panel_archived", "panel_home", "saved_views_open_cold",
    "saved_view_pick", "split_frame", "split_down", "split_tab_switch",
    "split_close_chord", "slash_open", "slash_type", "mention_open",
    "mention_type_more", "backend_to_mock", "settings_shortcuts",
]

ZONES = [
    "sidebar.collect", "sidebar.cold_scan", "palette.corpus",
    "palette.rank", "transcript.live_measure", "transcript.pass2_build",
    "a11y.publish", "search_index.sync", "settings.write",
    "main_pane.composer", "seg.render", "seg.postlayout", "seg.ui_build",
]


def pct(values, p):
    if not values:
        return None
    v = sorted(values)
    at = p * (len(v) - 1)
    lo = int(at)
    hi = min(lo + 1, len(v) - 1)
    return round(v[lo] + (v[hi] - v[lo]) * (at - lo), 3)


def zone_ms(step, zone):
    for part in step["zones"].split(","):
        if part.startswith(zone + "="):
            return float(part.split("=")[1].split("ms/")[0])
    return 0.0


def summarise_steps(runs):
    """runs: list of label -> [steps]. Median run's worst step, the
    step tail over every run, and each zone's median per-run maximum."""
    out = {}
    labels = {k for r in runs for k in r}
    for label in sorted(labels):
        per_run = [r[label] for r in runs if r.get(label)]
        if not per_run:
            continue
        worst = sorted(max(s["cpu"] for s in steps) for steps in per_run)
        job = sorted(
            max(steps, key=lambda s: s["cpu"])["allocs"] for steps in per_run)
        every = [s["cpu"] for steps in per_run for s in steps]
        entry = {
            "worst_median": round(worst[len(worst) // 2], 3),
            "worst_runs": [round(w, 2) for w in worst],
            "step_p50": pct(every, 0.5), "step_p95": pct(every, 0.95),
            "steps": len(per_run[0]),
            "allocs_worst_median": job[len(job) // 2],
            "zones": {},
        }
        for zone in ZONES:
            peaks = sorted(
                max((zone_ms(s, zone) for s in steps), default=0.0)
                for steps in per_run)
            if peaks[len(peaks) // 2] > 0:
                entry["zones"][zone] = round(peaks[len(peaks) // 2], 3)
        out[label] = entry
    return out


def run_script(uitest, name, text, scene="tabs"):
    with tempfile.TemporaryDirectory(prefix=f"hanabi-jobs-{name}.") as tmp:
        home = Path(tmp)
        sup = home / "Library" / "Application Support" / "hanabi"
        sup.mkdir(parents=True)
        (sup / "settings.json").write_text(json.dumps(cs.settings(scene)))
        script = home / f"{name}.e2e"
        script.write_text(text)
        env = dict(os.environ)
        env.update(cs.fixture_env(scene, home))
        done = subprocess.run(
            [str(uitest), "--e2e", str(script)], cwd=ROOT, env=env,
            capture_output=True, text=True, timeout=300)
        log = done.stdout + done.stderr
        steps = {}
        for line in log.splitlines():
            m = cs.STEP.match(line.strip())
            if m:
                d = m.groupdict()
                steps.setdefault(d["label"], []).append({
                    "step": int(d["step"]), "cpu": float(d["cpu"]),
                    "wall": float(d["wall"]), "systems": float(d["systems"]),
                    "end": float(d["end"]), "post": float(d["post"]),
                    "pre": float(d["pre"]), "allocs": int(d["allocs"]),
                    "zones": d["zones"],
                })
        errors = [l for l in log.splitlines()
                  if "E2E ERROR" in l or "[TIMEOUT]" in l][:8]
        return {"steps": steps, "rc": done.returncode, "errors": errors}


def streaming_scene():
    para = ("The ledger reconciles against the noon cutoff, and the "
            "late rows land below the total rather than changing it. "
            "Every pallet was weighed once, the duplicate reading is "
            "dropped, and the south field agrees with the sheet. ")
    block = (para * 3 + "\\n\\n- north field counted\\n"
             "- south field counted\\n- totals checked\\n\\n"
             "| Field | Total |\\n|---|---:|\\n| North | 412 |\\n"
             "| South | 268 |\\n\\n")
    lines = ["wait_frames 30", f"stream_token {block * 14}",
             "wait_frames 12",
             "perf_begin stream_between_tokens", "wait_frames 40", "perf_end",
             "perf_begin stream_tokens"]
    for i in range(80):
        lines.append(f"stream_token  token{i}")
        lines.append("wait_frames 1")
    lines += ["perf_end", 'expect_text "token79"']
    return "\n".join(lines) + "\n"


def typing_scene():
    lines = ["wait_frames 30", "click_ui composer_reply_input",
             "wait_frames 6", "perf_begin typing_short"]
    for _ in range(60):
        lines += ['type "x"', "wait_frames 1"]
    lines += ["perf_end",
              'type "' + ("the ledger reconciles at noon " * 110) + '"',
              "wait_frames 12", "perf_begin typing_long_draft"]
    for _ in range(60):
        lines += ['type "y"', "wait_frames 1"]
    lines += ["perf_end"]
    return "\n".join(lines) + "\n"


def hover_scene():
    # A hand moving down the sidebar: one row after another, a frame
    # each. Mouse motion is an immediate wake, so this frame is the whole
    # distance between the pointer arriving and the highlight landing --
    # and at -O0 it missed a 120 Hz budget on its own, before vsync had
    # any say (docs/perf/DAILY_DRIVER.md).
    lines = ["wait_frames 40", "perf_begin hover_sweep"]
    for i in range(120):
        lines += ["mouse_move 140 %d" % (180 + (i * 7) % 640),
                  "wait_frames 1"]
    lines.append("perf_end")
    return "\n".join(lines) + "\n"


SOAK_ARMS = {
    "idle_long": ("idle", {}),
    "scroll_long": ("read", {}),
    "resize_long": ("resize", {}),
    "split_scroll": ("read", {"HANABI_SPLIT": "t2"}),
    "scroll_sidebar": ("scrollall", {"HANABI_OPEN": ""}),
    "home2000": ("idle", {"HANABI_OPEN": ""}),
}


def soak(exe, name, frames=1200):
    scenario, extra = SOAK_ARMS[name]
    with tempfile.TemporaryDirectory() as td:
        home = Path(td)
        sup = home / "Library" / "Application Support" / "hanabi"
        sup.mkdir(parents=True)
        (sup / "settings.json").write_text(json.dumps(
            {"window_width": 1709, "window_height": 1050,
             "theme": "dark", "background": "smoke",
             "open_tabs": ["rbig"], "active_tab": "rbig"}))
        env = dict(os.environ)
        env.update(
            HOME=str(home), HANABI_CACHE_DIR=str(home / "cache"),
            HANABI_BACKEND="mock", HANABI_CONFIG="/nonexistent/hanabi/x.json",
            HANABI_MOCK_NOW="1781524800", TZ="UTC", HANABI_PROF="1",
            HANABI_WIN_W="1709", HANABI_WIN_H="1050",
            HANABI_SOAK_EVERY="100000", HANABI_SOAK_WARM_FRAMES="0",
            HANABI_STRESS=scenario, HANABI_OPEN="rbig",
            HANABI_BIG_TRANSCRIPT="1", HANABI_BIG_TURNS="500",
            HANABI_BIG_EVENTS="1", HANABI_STRESS_SESSIONS="2000",
            HANABI_SOAK=str(frames))
        env.update({k: v for k, v in extra.items() if v})
        for k, v in extra.items():
            if not v:
                env.pop(k, None)
        p = subprocess.run([str(exe), "--screenshot", str(home / "a.png")],
                           env=env, capture_output=True, text=True,
                           timeout=300, cwd=ROOT)
        log = p.stdout + p.stderr
        out = {"rc": p.returncode, "zones": {}}
        for line in log.splitlines():
            if "[soak] tail" in line:
                for part in line.split():
                    if "=" in part:
                        k, v = part.split("=", 1)
                        try:
                            out[k] = float(v)
                        except ValueError:
                            pass
            if line.startswith("[prof] ") and "ms total" not in line:
                parts = line.split()
                if len(parts) >= 6 and parts[1] in ZONES + [
                        "FRAME", "seg.post", "render.row.bubble",
                        "system.main_pane", "system.sidebar",
                        "measure.bubble_h", "text.rich_body_h"]:
                    label = "FRAME" if parts[1] == "FRAME" else parts[1]
                    try:
                        out["zones"][label] = float(parts[-1])
                    except ValueError:
                        pass
            if "ALLOCATIONS" in line:
                out["allocs_line"] = line.strip()
        return out


def launch(exe, fixture, n=9):
    import re
    rows = []
    for _ in range(n):
        with tempfile.TemporaryDirectory() as td:
            h = Path(td)
            s = h / "Library" / "Application Support" / "hanabi"
            s.mkdir(parents=True)
            settings = {"window_width": 1709, "window_height": 1050,
                        "theme": "dark", "background": "smoke",
                        "open_tabs": ["rbig"] if fixture == "big" else [],
                        "active_tab": "rbig" if fixture == "big" else ""}
            if fixture == "big":
                settings.update(
                    read_seq={f"s{k}": 40 + k % 900 for k in range(3585)},
                    last_read={f"s{k}": 1781520000 + k
                               for k in range(0, 3585, 2)},
                    tool_fold={f"s{k}": 1 for k in range(0, 3585, 11)})
            (s / "settings.json").write_text(json.dumps(settings))
            env = dict(os.environ, HOME=str(h),
                       HANABI_CACHE_DIR=str(h / "cache"),
                       HANABI_BACKEND="mock",
                       HANABI_CONFIG="/nonexistent/x.json",
                       HANABI_MOCK_NOW="1781524800", TZ="UTC",
                       HANABI_STARTUP_PROF="1")
            if fixture == "big":
                env.update(HANABI_STRESS_SESSIONS="3585",
                           HANABI_STRESS_ARCHIVED_COUNT="3107",
                           HANABI_BIG_TRANSCRIPT="1", HANABI_BIG_TURNS="500",
                           HANABI_BIG_EVENTS="1", HANABI_OPEN="rbig")
            p = subprocess.run([str(exe), "--screenshot", str(h / "a.png")],
                               env=env, capture_output=True, text=True,
                               cwd=ROOT, timeout=60)
            log = p.stdout + p.stderr
            row = {}
            for k, pat in [("ff", r"FirstFrame: (\d+) ms"),
                           ("startup", r"Startup: (\d+) ms"),
                           ("gfx", r"graphics::init\s*: (\d+) ms"),
                           ("seed", r"mock seed: ([\d.]+) ms")]:
                m = re.search(pat, log)
                row[k] = float(m.group(1)) if m else None
            row["hprof"] = [l.strip() for l in log.splitlines()
                            if "hprof" in l]
            rows.append(row)
    return {"median": {k: statistics.median([r[k] for r in rows
                                              if r[k] is not None])
                       for k in ("ff", "startup", "gfx", "seed")
                       if any(r[k] is not None for r in rows)},
            "ff_runs": [r["ff"] for r in rows],
            "hprof": rows[0]["hprof"]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(ROOT / "output" / "hanabi.exe"))
    ap.add_argument("--uitest",
                    default=str(ROOT / "output" / "hanabi_uitest.exe"))
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--only", default="clicks,custom,soak,launch")
    ap.add_argument("--json")
    a = ap.parse_args()
    only = a.only.split(",")
    result = {"load": os.getloadavg(), "exe": a.exe}
    if "clicks" in only:
        cs.EXE = Path(a.uitest)
        runs = []
        for _ in range(a.runs):
            merged = {}
            for scene in ("sidebar", "tabs", "split", "popovers",
                          "backend", "settings", "multiplex"):
                r = cs.run_scene(scene)
                if r["errors"]:
                    print("scene errors", scene, r["errors"], file=sys.stderr)
                merged.update(r["steps"])
            runs.append({k: v for k, v in merged.items() if k in LABELS})
        result["clicks"] = summarise_steps(runs)
    if "custom" in only:
        runs = []
        for _ in range(a.runs):
            merged = {}
            for name, text in (("streaming", streaming_scene()),
                               ("typing", typing_scene()),
                               ("hover", hover_scene())):
                r = run_script(a.uitest, name, text)
                if r["errors"]:
                    print("scene errors", name, r["errors"], file=sys.stderr)
                merged.update(r["steps"])
            runs.append(merged)
        result["custom"] = summarise_steps(runs)
    if "soak" in only:
        result["soak"] = {name: soak(a.exe, name) for name in SOAK_ARMS}
    if "launch" in only:
        result["launch"] = {f: launch(a.exe, f) for f in ("small", "big")}
    text = json.dumps(result, indent=1)
    if a.json:
        Path(a.json).write_text(text)
    print(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
