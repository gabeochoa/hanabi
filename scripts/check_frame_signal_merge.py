#!/usr/bin/env python3
"""scripts/check_frame_signal_merge.py — the frame loop merges signals wholesale.

hanabi::FrameSignals is the union of everything that can justify a frame. The
windowed loop in main.cpp aggregates the app's signals into the frame's, and
it used to do that field by field. That copy is a silent list: a field added
to the struct and set by the collector is simply not carried, the compiler is
happy, and the feature that depends on it is dead only in the WINDOWED build.

That is exactly what happened to tooltip_dwell -- collected correctly, dropped
in the copy, so the idle reveal the headless harness measured at 0.5s took
seconds in the real app. Both the unit tests and the scripted UI suite ran
against continuously pumped loops and could not see it.

So the copy is gone: FrameSignals::merge_from() ORs every field and carries a
static_assert on sizeof so a new field breaks the build until it is merged.
This check keeps the loop on that path -- a hand-rolled field-by-field copy in
main.cpp would compile and would silently re-open the same hole.

The other half of the same hole is a signal the policy knows about and
nobody produces. pending_click is the case in point: HandleClicks runs
after layout and sets HasClickListener.down, the UI-building systems
read it on the next rendered frame, and test_frame_activity can only
prove the policy wakes for the flag -- it can't link the collector, so
a collector that stopped reading down would leave every tap waiting
out the idle pulse with the unit test still green. Same for the
backdrop's field rate, which lives in the shell rather than the policy.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LOOP = ROOT / "src" / "main.cpp"
STRUCT = ROOT / "src" / "frame_activity.h"
COLLECT = ROOT / "src" / "frame_activity_collect.h"
SHELL = ROOT / "src" / "ecs" / "shell_chrome.h"

FIELD_COPY = re.compile(
    r"^\s*frameSignals\.(\w+)\s*=\s*(?:frameSignals\.\1\s*\|\|\s*)?appSignals\.",
    re.M,
)


# A listener's down reaching a named signal, within one assignment. The
# signal matters as much as the read: a click's down is an edge and
# belongs in the immediate pending_click, while a drag's is a level for
# as long as the button is held and belongs in dragging, because an
# immediate wake there redraws on every display callback.
PRODUCERS = (
    ("pending_click", "HasClickListener",
     "a tap nobody has read yet doesn't wake the loop, so it waits out "
     "the idle pulse whenever the backdrop is still"),
    ("dragging", "HasDragListener",
     "a held drag doesn't ask for the Active cadence"),
)


def producer_problems(collect: str, shell: str) -> list[str]:
    problems = []
    # Comments explain these at length, so only code counts.
    code = "\n".join(line for line in collect.splitlines()
                      if not line.lstrip().startswith("//"))
    for signal, component, why in PRODUCERS:
        pattern = re.compile(
            rf"s\.{signal}\s*=[^;]*{component}>\(\)\.down", re.S)
        if not pattern.search(code):
            problems.append(
                f"src/frame_activity_collect.h: {component}.down doesn't "
                f"reach s.{signal} -- {why}")
    shell_code = "\n".join(line for line in shell.splitlines()
                            if not line.lstrip().startswith("//"))
    if "backdrop_field_due(" not in shell_code:
        problems.append(
            "src/ecs/shell_chrome.h: the field request doesn't ask "
            "backdrop_field_due, so a busy UI hands the workers a CPU "
            "field a frame again")
    return problems


def check() -> list[str]:
    problems: list[str] = []
    loop = LOOP.read_text()
    struct = STRUCT.read_text()

    if "merge_from" not in struct:
        problems.append("src/frame_activity.h: FrameSignals has no merge_from")
    if "static_assert(sizeof(FrameSignals)" not in struct:
        problems.append(
            "src/frame_activity.h: merge_from has no sizeof static_assert, so "
            "a new field can be added without being merged")

    if "merge_from(hanabi::collect_app_frame_signals" not in loop:
        problems.append(
            "src/main.cpp: the frame loop does not merge the app signals "
            "wholesale via merge_from")

    stolen = sorted({m.group(1) for m in FIELD_COPY.finditer(loop)})
    if stolen:
        problems.append(
            "src/main.cpp: field-by-field signal copy is back for "
            + ", ".join(stolen)
            + " -- use merge_from so a new signal cannot be dropped")

    body = struct[struct.index("struct FrameSignals"):]
    body = body[: body.index("\n};")]
    declared = len(re.findall(r"^\s{4}bool \w+ = false;", body, re.M))
    merged = len(re.findall(r"^\s{8}\w+ = \w+ \|\| o\.\w+;", body, re.M))
    if declared and merged != declared:
        problems.append(
            f"src/frame_activity.h: {declared} signal fields declared but "
            f"{merged} merged in merge_from")
    problems += producer_problems(COLLECT.read_text(), SHELL.read_text())
    return problems


def main() -> int:
    if "--selftest" in sys.argv:
        cases = [
            ("clean", "frameSignals.merge_from(hanabi::collect_app_frame_signals(app));", True),
            ("plain copy", "frameSignals.caret = appSignals.caret;", False),
            ("or copy", "frameSignals.timer = frameSignals.timer || appSignals.timer;", False),
            ("comment", "// frameSignals.caret = appSignals.caret;", True),
        ]
        failed = []
        for name, body, should_pass in cases:
            hit = False
            for match in FIELD_COPY.finditer(body):
                line_start = body.rfind("\n", 0, match.start()) + 1
                if not body[line_start:].lstrip().startswith(("//", "*", "/*")):
                    hit = True
            if (not hit) != should_pass:
                failed.append(name)
        good = ("s.pending_click = s.pending_click ||\n"
                "    (e->has<HasClickListener>() && e->get<HasClickListener>().down);\n"
                "s.dragging = s.dragging || e->get<HasDragListener>().down;\n")
        shell = "due = hanabi::backdrop_field_due(time, entry->requested_time);"
        producer_cases = [
            ("producers", good, shell, 0),
            ("click dropped", good.replace("pending_click", "timer"), shell, 1),
            ("click in a comment",
             "// s.pending_click = e->get<HasClickListener>().down;\n"
             "s.dragging = e->get<HasDragListener>().down;", shell, 1),
            ("field rate dropped", good, "due = time != entry->requested_time;", 1),
        ]
        for name, collect, shell_body, want in producer_cases:
            if len(producer_problems(collect, shell_body)) != want:
                failed.append(name)
        if failed:
            print("check_frame_signal_merge selftest: FAIL: " + ", ".join(failed))
            return 1
        print(f"check_frame_signal_merge selftest: {len(cases) + len(producer_cases)} cases passed")
        return 0

    problems = check()
    if problems:
        print("check_frame_signal_merge: FAIL")
        for problem in problems:
            print(f"  {problem}")
        return 1
    text = STRUCT.read_text()
    body = text[text.index("struct FrameSignals"):]
    body = body[: body.index("\n};")]
    declared = len(re.findall(r"^\s{4}bool \w+ = false;", body, re.M))
    print(f"check_frame_signal_merge: ok ({declared} signals merged wholesale)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
