#!/usr/bin/env bash
# scripts/windowed_smoke_gate.sh — the real window runs for several seconds
# with lava moving, zooms and unzooms on a double-click, folds the sidebar,
# and takes a live corner drag, without an assertion and with drawables
# actually reaching the screen the whole time.
#
#   zig build windowed-smoke-gate      # builds the harness, then runs this
#   scripts/windowed_smoke_gate.sh     # the same, once output/ is built
#
# Why it exists. Every headless gate was green over the v0.2.0+1915 crash,
# because none of them opens a swapchain pass: a double-click zoom called
# [NSWindow zoom:] inside the systems, AppKit pumped a nested run loop to
# animate it, the resize draw re-entered the frame callback, and the nested
# frame opened a second Sokol pass inside the first. A backdrop lane had even
# measured presented drawables in a real window -- it just never zoomed one.
# This gate does the ordinary things a person does to a window, in one run,
# so the next defect that only a real window can reach has somewhere to land.
#
# The work is tests/ui/windowed_smoke_lava_zooms_folds_and_resizes.e2e, run
# alone through the ordinary runner under the `all` policy. It lives with the
# other native scripts and the default headless policy skips it there. Going
# through the runner is the point: an isolated HOME, the offline mock, the
# supervisor, and a manifest record all come for free, and this file adds only
# what a script can't say about itself -- that the log carries no assertion,
# that every resize the script asked for really moved the window, and that
# the presented summary exists at all.
#
# It opens a window and brings it forward. Counts are floors set far under
# what a loaded box delivers (100 presented drawables and 30 backdrop installs
# over six-plus seconds, against roughly 60 of each a second when idle), so
# the gate fails on a frozen or still window, not on a busy one. Assertions
# stay enabled in the app build -- there's no NDEBUG -- which is what makes
# "zero assertions" a measurement rather than a hope.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
SCRIPT="windowed_smoke_lava_zooms_folds_and_resizes"
if [ ! -x output/hanabi_uitest.exe ]; then
    echo "windowed_smoke_gate: output/hanabi_uitest.exe not found — run 'zig build windowed-smoke-gate'." >&2
    exit 2
fi
if [ ! -f "tests/ui/$SCRIPT.e2e" ]; then
    echo "windowed_smoke_gate: tests/ui/$SCRIPT.e2e is missing." >&2
    exit 2
fi

# A private directory for the one script, its log and its manifest: sibling
# checkouts run gates on this box at the same time, and the runner's default
# /tmp logs would let one lane read another lane's evidence.
WORK="$(mktemp -d /tmp/hanabi-windowed-smoke.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/tests" "$WORK/logs"
cp "tests/ui/$SCRIPT.e2e" "$WORK/tests/"

echo "=== windowed smoke: lava, three zooms, a fold, a corner drag ==="
HANABI_UI_POLICY=all HANABI_UI_TESTS="$WORK/tests" \
    HANABI_UI_LOG_DIR="$WORK/logs" HANABI_UI_MANIFEST="$WORK/manifest.jsonl" \
    HANABI_UI_TIMEOUT="${HANABI_WINDOWED_SMOKE_TIMEOUT:-120}" \
    bash scripts/run_ui_tests.sh > "$WORK/run.log" 2>&1
RC=$?
sed 's/^/  /' "$WORK/run.log"
LOG="$WORK/logs/hanabi_uitest_$SCRIPT.log"
fail=0
if [ ! -f "$LOG" ]; then
    echo "  FAIL no script log: the window never ran"
    exit 1
fi

# The script's own evidence first, so a failure below can be read against what
# the window actually did.
grep -E '^\[windowed-smoke\]' "$LOG" | sed 's/^/  /' || true

if grep -qiE 'assertion failed|sg_begin_pass|cur_pass' "$LOG"; then
    echo "  FAIL assertion in the windowed run:"
    grep -iE 'assertion failed|sg_begin_pass|cur_pass' "$LOG" | sed 's/^/        /'
    fail=1
else
    echo "  assertions     0"
fi
# Six zoom moves and two drag moves. Fewer means a gesture quietly did nothing.
moves=$(grep -c '^\[windowed-smoke\] moved ' "$LOG" || true)
echo "  resizes        $moves of 8 moved the window"
[ "$moves" -eq 8 ] || { echo "  FAIL expected 8 real resizes, saw $moves"; fail=1; }
summary=$(grep -m1 '^\[windowed-smoke\] SUMMARY' "$LOG" || true)
[ -n "$summary" ] || { echo "  FAIL no SUMMARY: presented drawables weren't measured"; fail=1; }
if [ "$RC" -ne 0 ]; then
    echo "  FAIL runner exited $RC"
    tail -20 "$LOG" | sed 's/^/        /'
    fail=1
fi
[ "$fail" -eq 0 ] && echo "windowed smoke gate: PASS"
exit "$fail"
