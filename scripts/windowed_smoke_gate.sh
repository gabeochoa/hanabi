#!/usr/bin/env bash
# scripts/windowed_smoke_gate.sh — the real window runs for several seconds
# with lava moving, zooms and unzooms on a double-click, folds the sidebar,
# takes a live corner drag, receives files dragged in from another process,
# moves tabs around splits and a Multiplex with the cursor itself, and
# scrolls up through a very tall turn in a split to the top, and
# scrolls six cells of distinct metadata through two folds,
# without an assertion and with drawables actually reaching the screen.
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
# Drag and drop joined it for the same reason. A bridge test handed a
# pasteboard to the view classes and called the destination itself, injected
# tab drags held each press at its own point for a whole frame, and the
# fuzzer only ever dragged outer tabs onto Multiplex cells -- all green,
# while a reader's file drops did nothing, a tab drag begun during a slow
# frame snapped back, and a cell's tab couldn't be moved at all. Those
# scripts run at the real frame cadence, because the cadence the harness
# lends a script is itself one of the things that hid them.
#
# The scroll joined it the same way again. A turn of 1,500 pasted lines
# was one label, that label spent Sokol's whole vertex buffer the moment it
# touched the clip, and Sokol dropped the tab bars, headers, composer docks
# and the sibling pane that draw after it -- with every widget still
# reporting itself painted, so no geometry or text assertion could see it.
# That script reads the presented drawable's pixels and each frame's draw
# counts instead.
#
# A trackpad pinch joined it for the same reason again, and then taught the
# same lesson once more. The first version switched the zoom on in its own
# settings and stated a whole gesture as one windowless event carrying 0.3,
# so it stayed green over a build where simply pinching the trackpad did
# nothing: both switches shipped off, and no event a hand would recognize
# had ever been through the monitor. The script configures nothing now, and
# it puts three gestures of small ticks on NSApp's queue for the live window
# -- there's no hand on a trackpad in a gate, and the script says so. This
# file counts those ticks in the monitor's log, because the shape of the
# gesture is the part the script can't assert about itself, and one large
# delta shouldn't be able to pass for it again.
#
# The metadata Multiplex joined it after a real window exhausted Sokol's
# image pool on label-sized halos (afterhours_gaps.md #672), with a layout
# warning per sidebar child per fold beside it. Neither failure needs a
# swapchain in principle, but both need the real cadence, the real window
# size and a fixture whose labels don't cluster -- and the assertion that
# matters is about the log, which only this file can read. So the gate now
# fails on any pool exhaustion or failed sg_make_* in any of its windows,
# and on any sidebar or clipped-mini-tab layout warning.
#
# The work is the windowed_smoke, windowed_*_drag*, windowed_scroll*,
# windowed_pinch* and windowed_metadata*
# scripts, run through
# the ordinary runner under the `all` policy. They live with the other
# native scripts and the default headless policy skips them there. Going
# through the runner is the point: an isolated HOME, the offline mock, the
# supervisor, and a manifest record all come for free, and this file adds only
# what a script can't say about itself -- that the logs carry no assertion,
# that every resize the script asked for really moved the window, that the
# presented summary exists, that AppKit really delivered the file drags, and
# that the scroll really read pixels back with no overrun frame.
#
# The cursor is one machine-wide resource, so the gate holds a lock on it.
# Two checkouts dragging at once isn't a flake to retry through: each one's
# press lands wherever the other left the pointer.
#
# It opens a window and brings it forward. Counts are floors set far under
# what a loaded box delivers (100 presented drawables and 30 backdrop installs
# over six-plus seconds, against roughly 60 of each a second when idle), so
# the gate fails on a frozen or still window, not on a busy one. Assertions
# stay enabled in the app build -- there's no NDEBUG -- which is what makes
# "zero assertions" a measurement rather than a hope.
set -uo pipefail
if [ "${HANABI_CURSOR_LOCKED:-}" != 1 ] && command -v lockf >/dev/null; then
    HANABI_CURSOR_LOCKED=1 exec lockf -k -t 900 /tmp/hanabi-cursor.lock bash "$0" "$@"
fi
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
SCRIPT="windowed_smoke_lava_zooms_folds_and_resizes"
SCROLL="windowed_scroll_up_through_a_tall_turn_keeps_the_window"
PINCH="windowed_pinch_zooms_through_appkit"
POOL="windowed_metadata_multiplex_scrolls_and_folds"
DRAGS=(
    windowed_file_drag_from_another_process_sends
    windowed_tab_drags_reorder_join_and_split
    windowed_multiplex_tab_drags_both_ways
    windowed_titlebar_drag_moves_the_window
)
if [ ! -x output/hanabi_uitest.exe ]; then
    echo "windowed_smoke_gate: output/hanabi_uitest.exe not found — run 'zig build windowed-smoke-gate'." >&2
    exit 2
fi
for script in "$SCRIPT" "$SCROLL" "$PINCH" "$POOL" "${DRAGS[@]}"; do
    if [ ! -f "tests/ui/$script.e2e" ]; then
        echo "windowed_smoke_gate: tests/ui/$script.e2e is missing." >&2
        exit 2
    fi
done

# A private directory for the one script, its log and its manifest: sibling
# checkouts run gates on this box at the same time, and the runner's default
# /tmp logs would let one lane read another lane's evidence.
WORK="$(mktemp -d /tmp/hanabi-windowed-smoke.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/tests" "$WORK/logs"
for script in "$SCRIPT" "$SCROLL" "$PINCH" "$POOL" "${DRAGS[@]}"; do cp "tests/ui/$script.e2e" "$WORK/tests/"; done

echo "=== windowed smoke: lava, three zooms, a fold, a corner drag, real drags, a tall scroll ==="
HANABI_UI_POLICY=all HANABI_UI_TESTS="$WORK/tests" \
    HANABI_UI_LOG_DIR="$WORK/logs" HANABI_UI_MANIFEST="$WORK/manifest.jsonl" \
    HANABI_UI_TIMEOUT="${HANABI_WINDOWED_SMOKE_TIMEOUT:-300}" \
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
# The graphics census after the resizes. It reads the device's own
# allocatedSize for every buffer, image and window texture, because the
# totals alone spent two rounds saying "graphics" without saying whose.
grep -E '^Graphics: (sokol|sgl|window|layer)' "$LOG" | sed 's/^/  /' || true
grep -qE '^Graphics: window depth_format=0 depth=0x0 depth_allocated=0 ' "$LOG" || {
    echo "  FAIL the window holds a depth-stencil texture nothing tests"; fail=1; }
grep -qE '^Graphics: layer .*max_drawables=2 ' "$LOG" || {
    echo "  FAIL the layer didn't give the spare drawable back after the resizes"; fail=1; }
# The caps follow the window the resizes actually left behind
# (src/util/draw_budget.h). A floor hardcoded here would call the
# correct buffers for a tall display wrong.
final=$(printf '%s\n' "$summary" | sed -nE 's/.* final=([0-9]+)x([0-9]+).*/\1 \2/p')
expected=$(/usr/bin/python3 -c '
import sys
w,h=map(int,sys.argv[1:3]); area=w*h
def rounded(value,step,floor): return max(floor,(value+step-1)//step*step)
print(rounded(area//20,16384,163840),rounded(area//384,1024,8192))' $final)
set -- $expected
grep -qE "^Graphics: sgl context=1 vertices_cap=$1 commands_cap=$2 " "$LOG" || {
    echo "  FAIL Sokol's buffers aren't the sizes Hanabi asked for ($1 vertices, $2 commands)"; fail=1; }
# Each drag script's own evidence, and the counts a script can't assert
# about itself. A file drag AppKit ended with operation=0 never reached the
# destination, whatever the composer happened to show afterwards.
for script in "${DRAGS[@]}"; do
    drag_log="$WORK/logs/hanabi_uitest_$script.log"
    if [ ! -f "$drag_log" ]; then
        echo "  FAIL no log for $script: that window never ran"
        fail=1
        continue
    fi
    grep -E '^\[native-drag\] (destination|file drag|press|release)' "$drag_log" |
        sed 's/^/  /' || true
    if grep -qiE 'assertion failed|sg_begin_pass|cur_pass' "$drag_log"; then
        echo "  FAIL assertion in $script"
        fail=1
    fi
done
file_log="$WORK/logs/hanabi_uitest_${DRAGS[0]}.log"
drops=$(grep -cE '^\[native-drag\] file drag to .*operation=1 ' "$file_log" 2>/dev/null || true)
performed=$(grep -c '\[drag\] perform ' "$file_log" 2>/dev/null || true)
echo "  file drags     $drops of 2 ended in copy, $performed performDragOperation"
[ "$drops" -eq 2 ] && [ "$performed" -ge 2 ] || {
    echo "  FAIL AppKit didn't deliver both file drags to the content view"; fail=1; }
grep -q 'content=_sapp_macos_view' "$file_log" &&
    grep -q 'window_registered= ' "$file_log" || {
    echo "  FAIL the destination wasn't sokol's view with its window unregistered"; fail=1; }
scroll_log="$WORK/logs/hanabi_uitest_$SCROLL.log"
if [ ! -f "$scroll_log" ]; then
    echo "  FAIL no log for $SCROLL: that window never ran"
    fail=1
else
    grep -E '^\[presented\]' "$scroll_log" | sed 's/^/  /' || true
    reads=$(grep -c '^\[presented\] \(start\|inside-tall-turn\|still-inside\|top\|settled\) ' "$scroll_log" || true)
    strips=$(grep -c '^\[presented\] flat_between ' "$scroll_log" || true)
    echo "  tall scroll    $reads of 5 drawable reads, $strips flat strips"
    [ "$reads" -eq 5 ] && [ "$strips" -eq 4 ] || {
        echo "  FAIL the scroll didn't read the drawable at every checkpoint"; fail=1; }
    if grep -E '^\[presented\].*overflow=[1-9]' "$scroll_log" >/dev/null; then
        echo "  FAIL a frame overran Sokol during the scroll"; fail=1
    fi
    if grep -qiE 'assertion failed|sg_begin_pass|cur_pass' "$scroll_log"; then
        echo "  FAIL assertion in $SCROLL"; fail=1
    fi
fi
pinch_log="$WORK/logs/hanabi_uitest_$PINCH.log"
if [ ! -f "$pinch_log" ]; then
    echo "  FAIL no log for $PINCH: the pinch window never ran"
    fail=1
else
    grep -E '^\[pinch\]' "$pinch_log" | sed 's/^/  /' || true
    monitors=$(grep -c '^\[pinch\] monitor ' "$pinch_log" || true)
    # Three gestures, twenty-four ticks of 0.012 each plus an ended. Every
    # event has to name the live window the way a trackpad's does, and no
    # tick may be large enough to reach the threshold on its own: the zoom
    # below is only evidence about accumulation while that's true.
    windowed=$(grep -cE '^\[pinch\] monitor .*window=1$' "$pinch_log" || true)
    ticks=$(grep -cE '^\[pinch\] monitor mag=-?0\.0120 .*window=1$' "$pinch_log" || true)
    began=$(grep -c '^\[pinch\] monitor .*phase=began ' "$pinch_log" || true)
    ended=$(grep -c '^\[pinch\] monitor .*phase=ended ' "$pinch_log" || true)
    portals=$(grep -c '^\[pinch\] portal ' "$pinch_log" || true)
    snaps=$(grep -cE '^\[pinch\] zoom .*snapshot=[1-9]' "$pinch_log" || true)
    echo "  pinch          $monitors monitor events ($ticks small ticks, $began began, $ended ended, $windowed on the live window), $snaps snapshots, $portals portals in the drawable"
    [ "$monitors" -ge 75 ] && [ "$windowed" -eq "$monitors" ] && \
        [ "$ticks" -ge 72 ] && [ "$began" -ge 3 ] && [ "$ended" -ge 3 ] && \
        [ "$snaps" -eq 3 ] && [ "$portals" -eq 3 ] || {
        echo "  FAIL AppKit didn't deliver three small-tick gestures on the live window, or a portal ran without its snapshot"; fail=1; }
    if grep -qiE 'assertion failed|sg_begin_pass|cur_pass' "$pinch_log"; then
        echo "  FAIL assertion in $PINCH"; fail=1
    fi
fi
# The pools, across every window this gate opened. IMAGE_POOL_EXHAUSTED and
# a failed sg_make_image are the pair the real run reported; views and
# samplers ride along because which pool says it first is an accident of
# what else the process holds -- the reproduction exhausted views, the
# window exhausted images, and they're the same defect (#672).
pool_hits=0
layout_hits=0
for script in "$SCRIPT" "$SCROLL" "$PINCH" "$POOL" "${DRAGS[@]}"; do
    log="$WORK/logs/hanabi_uitest_$script.log"
    [ -f "$log" ] || { echo "  FAIL no log for $script: that window never ran"; fail=1; continue; }
    hits=$(grep -ciE 'IMAGE_POOL_EXHAUSTED|VIEW_POOL_EXHAUSTED|SAMPLER_POOL_EXHAUSTED|pool exhausted|sg_make_(image|view|sampler) failed' "$log" || true)
    pool_hits=$((pool_hits + hits))
    if [ "$hits" -ne 0 ]; then
        echo "  FAIL $hits Sokol pool failure(s) in $script:"
        grep -iE 'IMAGE_POOL_EXHAUSTED|VIEW_POOL_EXHAUSTED|SAMPLER_POOL_EXHAUSTED|pool exhausted|sg_make_(image|view|sampler) failed' "$log" | head -8 | sed 's/^/        /'
        fail=1
    fi
    # The fold and the clipped mini tab, by the widgets that warned. This
    # deliberately doesn't claim the whole log is warning-free: a 175pt
    # cell still has pane-header arithmetic of its own, and folding that
    # into this gate would only teach somebody to widen the fixture.
    warns=$(grep -cE "\[WARN\].*('sb_|'rail_|smart_item|'sv_(icon|label|count)'|folder_(name|head_)|'chat_row'|'row_(title|age)'|mini_tab_[^']*' has [0-9]+px of padding|in parent 'sidebar')" "$log" || true)
    layout_hits=$((layout_hits + warns))
    if [ "$warns" -ne 0 ]; then
        echo "  FAIL $warns sidebar or mini-tab layout warning(s) in $script:"
        grep -E "\[WARN\].*('sb_|'rail_|smart_item|'sv_(icon|label|count)'|folder_(name|head_)|'chat_row'|'row_(title|age)'|mini_tab_[^']*' has [0-9]+px of padding|in parent 'sidebar')" "$log" | head -8 | sed 's/^/        /'
        fail=1
    fi
done
echo "  sokol pools    $pool_hits exhaustions or failed sg_make_* across scrolling and folds"
echo "  fold warnings  $layout_hits sidebar or clipped-mini-tab layout warnings"
if [ "$RC" -ne 0 ]; then
    echo "  FAIL runner exited $RC"
    for script in "$SCRIPT" "$SCROLL" "$PINCH" "$POOL" "${DRAGS[@]}"; do
        echo "        --- $script"
        tail -12 "$WORK/logs/hanabi_uitest_$script.log" 2>/dev/null | sed 's/^/        /'
    done
    fail=1
fi
[ "$fail" -eq 0 ] && echo "windowed smoke gate: PASS"
exit "$fail"
