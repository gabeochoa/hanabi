#!/usr/bin/env bash
# scripts/resize_drive_gate.sh — a LIVE window resize, driven through
# AppKit's own resize tracking loop, has to keep painting every size and end
# exactly where the pointer left it.
#
# What runs: output/hanabi.exe, windowed, mock backend, isolated HOME, with
# HANABI_RESIZE_DRIVE posting real NSEvents at the window's resize corner
# (src/resize_drive.mm has the mechanism and its one limitation: the events
# enter through NSApp's queue, not the window server, so presentation timing
# against a real cursor is not what is measured here). Two scenes: the
# typical thread (t2) and the 3,672-message fixture; each goes wider and
# shorter, narrower, then back, and settles -- net zero, so the settled size is
# the starting size to the pixel.
#
# What is asserted, all counts (this box is shared; a millisecond budget on
# it is a coin flip -- docs/perf/GATES.md):
#   liveness      live_starts == 1 and live_ends == 1: AppKit's tracking loop
#                 actually ran (NSWindowWillStart/DidEndLiveResize), so the
#                 drag reached the path a person's drag takes.
#   progression   frames_live >= 90% of the sizes AppKit applied, and every
#                 applied size was painted: sizes_skipped == 0 (a skipped size
#                 is a frame change the content lagged behind by a step).
#   settle        the last frame drawn is the window's settled size (the content
#                 is the window, exactly), at least one frame was drawn after
#                 the live resize ended, and the window is within 4 px of the
#                 pointer's final position. Not exactly AT it: AppKit's
#                 tracking loop sizes the frame from the last drag it
#                 processed and a mouse-up moves nothing, and under posted
#                 events it lands 1-2 px short now and then (the window
#                 server delivers a real pointer's last event). That slack is
#                 AppKit's, and it is printed; the content-equals-window
#                 check is the app's and it is exact.
#   exactness     HANABI_NATURAL_AUDIT=1 re-measures every render-cache hit
#                 served at a width the pair does not hold -- by the
#                 natural-width rule or by the entry's fit interval:
#                 natural_mismatch must be absent and, on the big fixture,
#                 natural_audited must be > 0 so the rules were exercised,
#                 not merely not wrong.
#   reuse         on the big fixture, whose assistant turns all WRAP, the fit
#                 interval must be what serves them: cache.interval_hit >= 100
#                 and cache.msgrender_miss < cache.interval_hit over the run.
#                 A build without the interval reads 0 hits against ~380
#                 misses a frame (measured, b6d82ef); with it, ~330 hits
#                 against ~60 misses. Counts, not milliseconds, so it holds
#                 on a loaded box.
#   smoke         the backdrop makes its first texture and then stretches
#                 it for the whole drag (smoke.sync_regen <= 2, a handful of
#                 async requests at most), and the typical scene's live
#                 frame CPU stays under a ceiling. Keying the smoke cache
#                 on the exact size re-evaluated the whole CPU field per
#                 pixel -- cpu_p50 about 16 ms against 2.3 with the stretch,
#                 and the half-second step crossing mid-frame aborted the
#                 app outright -- so the ceiling sits at 8 ms, halfway in
#                 thread-CPU terms, which a loaded box doesn't move.
#   catalog       the post-frame catalog work (menu counts, notification
#                 transitions) rebuilds a handful of times in a whole drag,
#                 not once a frame. It ran per rendered frame until
#                 2026-12-20 and cost 6.6 ms of a 12.7 ms resize step at
#                 9,000 sessions -- after the measured frame, so the frame
#                 looked cheap while the drag presented at 72 Hz. Counts,
#                 not milliseconds. PHASES and PRESENTED lines are printed
#                 and must exist: presented drawables are what a person
#                 sees, and a gate that can't read them isn't measuring the
#                 drag.
#   layout        every live frame's layout equals the window it drew into
#                 (LAYOUT stale=0: viewport, UI resolution, workspace, root
#                 and panel cards), and the drawable that reaches the screen
#                 is the window's size at that moment (VISUAL). Layout was
#                 exact even while the panels visibly lagged on 2026-12-20 --
#                 the drawable presented a refresh or two after AppKit moved
#                 the frame -- so the gate reads both, or it would pass the
#                 defect a person reported.
#   fail closed   a non-zero exit, a missing SUMMARY, a missing prof table,
#                 or a missing smoke counter is a FAIL, not a skip.
# It also PRINTS the timing percentiles (app frame CPU/wall, inter-frame gap,
# resize-step gap) for the log; only the smoke ceiling above is gated.
#
# Planted control: `--selftest` runs a real arm, then zeroes its same-step
# draw count and requires the gate to FAIL on it. The framework owns that draw
# now and offers no switch to turn it off, so pretending an environment
# variable still plants the regression would only test whether anyone noticed.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
EXE="${HANABI_RESIZE_DRIVE_EXE:-$ROOT/output/hanabi.exe}"
# The default pattern never makes the window TALLER than it starts: AppKit
# stops a live resize at the bottom of the screen's visible frame while the
# pointer keeps going, and on a 982-pt built-in display the 760-pt window has
# ~49 pt below it, so the old "grow 150 down first" pattern ended the net-zero
# drag at 1100x799-801 (2026-10-02, external display gone). Width still grows
# (there is room on both sides); height shrinks first and returns.
PATTERN="${HANABI_RESIZE_DRIVE_PATTERN:-grow:300x-150:150,grow:-500x100:150,grow:200x50:80}"
if [ ! -x "$EXE" ]; then
    echo "resize_drive_gate: $EXE not found — run 'zig build' first." >&2
    exit 2
fi

selftest=0
[ "${1:-}" = "--selftest" ] && selftest=1

run_scene() {  # name tab extra-env... ; sets LOG
    local name=$1 tab=$2; shift 2
    local H; H="$(mktemp -d)"
    mkdir -p "$H/Library/Application Support/hanabi"
    printf '{"window_width":1100,"window_height":760,"open_tabs":["%s"],"active_tab":"%s","theme":"dark"}\n' \
        "$tab" "$tab" > "$H/Library/Application Support/hanabi/settings.json"
    LOG="$H/run.log"
    env HOME="$H" HANABI_BACKEND=mock HANABI_CONFIG=/nonexistent/resize-drive.json \
        HANABI_MOCK_NOW=1787000000 HANABI_PROF=1 HANABI_NATURAL_AUDIT=1 \
        HANABI_RESIZE_DRIVE="$PATTERN" "$@" \
        timeout 240 "$EXE" > "$LOG" 2>&1
    RC=$?
    SCENE_HOME="$H"
}

field() { grep -oE "$2=[-0-9.x]+" <<< "$1" | head -1 | cut -d= -f2; }

check_scene() {  # name expect_audited(0|1) -> prints, returns 0/1
    local name=$1 want_audited=$2 fail=0
    local summary; summary=$(grep -m1 '\[resize-drive\] SUMMARY' "$LOG" || true)
    local cadence; cadence=$(grep -m1 '\[resize-drive\] CADENCE' "$LOG" || true)
    echo "  --- $name"
    if [ "$RC" -ne 0 ]; then echo "  FAIL exit $RC"; tail -5 "$LOG" | sed 's/^/        /'; return 1; fi
    if [ -z "$summary" ]; then echo "  FAIL no SUMMARY line: the drive measured nothing"; return 1; fi
    if ! grep -q '^\[prof\]' "$LOG"; then echo "  FAIL no prof table: the audit could not be read"; return 1; fi
    local starts ends frames notes skipped final settle syncd
    starts=$(field "$summary" live_starts); ends=$(field "$summary" live_ends)
    syncd=$(field "$summary" sync_draws)
    frames=$(field "$summary" frames_live); notes=$(field "$summary" notes)
    skipped=$(field "$summary" sizes_skipped); final=$(field "$summary" final)
    settle=$(field "$summary" settle_frames); lastframe=$(field "$summary" last_frame)
    local audited mismatch interval misses
    audited=$(grep -oE 'cache\.natural_audited +[0-9]+' "$LOG" | awk '{print $2}'); audited=${audited:-0}
    mismatch=$(grep -oE 'cache\.natural_mismatch +[0-9]+' "$LOG" | awk '{print $2}'); mismatch=${mismatch:-0}
    interval=$(grep -oE 'cache\.interval_hit +[0-9]+' "$LOG" | awk '{print $2}'); interval=${interval:-0}
    misses=$(grep -oE 'cache\.msgrender_miss +[0-9]+' "$LOG" | awk '{print $2}'); misses=${misses:-0}
    local smoke_sync smoke_async cpu_p50
    # The smoke field is a shader now; the synchronous CPU field the gate
    # was written against survives only as the one-frame fallback before
    # the shader's first texture lands.
    smoke_sync=$(grep -oE '(smoke\.sync_regen|backdrop\.gpu_cpu_fallback) +[0-9]+' "$LOG" | awk '{s+=$2} END {if (NR) print s}')
    smoke_async=$(grep -oE 'smoke\.async_regen +[0-9]+' "$LOG" | awk '{print $2}'); smoke_async=${smoke_async:-0}
    cpu_p50=$(field "$summary" cpu_p50)
    printf '  %-14s live_starts=%s live_ends=%s\n' liveness "$starts" "$ends"
    printf '  %-14s frames=%s applied_sizes=%s sizes_skipped=%s same_step_draws=%s\n' progression "$frames" "$notes" "$skipped" "$syncd"
    printf '  %-14s window=%s last_frame=%s settle_frames=%s (pointer left it at 1100x760)\n' settle "$final" "$lastframe" "$settle"
    printf '  %-14s natural_audited=%s natural_mismatch=%s\n' exactness "$audited" "$mismatch"
    printf '  %-14s interval_hits=%s render_misses=%s\n' reuse "$interval" "$misses"
    printf '  %-14s %s\n' timing "$(grep -oE 'cpu_p50=.* gap_max=[^ ]*' <<< "$summary")"
    printf '  %-14s sync_regen=%s async_regen=%s cpu_p50=%sms\n' smoke "${smoke_sync:-none}" "$smoke_async" "${cpu_p50:-none}"
    printf '  %-14s %s\n' cadence "$(sed 's/\[resize-drive\] CADENCE //' <<< "$cadence")"
    local phases presented counts_rebuild notify_rebuild
    phases=$(grep -m1 '\[resize-drive\] PHASES' "$LOG" || true)
    presented=$(grep -m1 '\[resize-drive\] PRESENTED' "$LOG" || true)
    counts_rebuild=$(grep -oE 'catalog\.counts_rebuild +[0-9]+' "$LOG" | awk '{print $2}')
    notify_rebuild=$(grep -oE 'catalog\.notify_rebuild +[0-9]+' "$LOG" | awk '{print $2}')
    printf '  %-14s %s\n' phases "$(sed 's/\[resize-drive\] PHASES //' <<< "$phases")"
    printf '  %-14s %s\n' presented "$(sed 's/\[resize-drive\] PRESENTED //' <<< "$presented")"
    printf '  %-14s counts_rebuild=%s notify_rebuild=%s over %s live frames\n' catalog "${counts_rebuild:-none}" "${notify_rebuild:-none}" "$frames"
    local layout_line visual_line
    layout_line=$(grep -m1 '\[resize-drive\] LAYOUT' "$LOG" || true)
    visual_line=$(grep -m1 '\[resize-drive\] VISUAL' "$LOG" || true)
    printf '  %-14s %s\n' layout "$(sed 's/\[resize-drive\] LAYOUT //' <<< "$layout_line")"
    printf '  %-14s %s\n' visual "$(sed 's/\[resize-drive\] VISUAL //' <<< "$visual_line")"
    [ "$starts" = 1 ] && [ "$ends" = 1 ] || { echo "  FAIL liveness: AppKit's live resize did not start and end once"; fail=1; }
    [ -n "$notes" ] && [ "$notes" -ge 20 ] || { echo "  FAIL progression: fewer than 20 sizes applied (${notes:-none}) -- the drag did not happen"; fail=1; }
    if [ -n "$frames" ] && [ -n "$notes" ]; then
        awk -v f="$frames" -v n="$notes" 'BEGIN { exit !(f * 10 < n * 9) }' && { echo "  FAIL progression: frames ($frames) under 90% of applied sizes ($notes)"; fail=1; }
    fi
    [ "$skipped" = 0 ] || { echo "  FAIL progression: $skipped applied sizes were never painted"; fail=1; }
    # Every applied size drawn INSIDE its own step (sokol_impl.mm's
    # windowDidResize draw). Without it a size is still painted -- one display
    # tick later, the window server waiting on the fence -- so "never painted"
    # alone caught the planted regression only by luck once frames got cheap.
    if [ -n "$syncd" ] && [ -n "$notes" ]; then
        awk -v s="$syncd" -v n="$notes" 'BEGIN { exit !(s * 10 < n * 9) }' && { echo "  FAIL progression: only $syncd of $notes applied sizes were drawn in their own step"; fail=1; }
    fi
    [ "$final" = "$lastframe" ] || { echo "  FAIL settle: the last frame ($lastframe) is not the settled window ($final)"; fail=1; }
    local fw fh; fw=${final%x*}; fh=${final#*x}
    if [ -z "$fw" ] || [ -z "$fh" ] || [ $((fw - 1100)) -gt 4 ] || [ $((1100 - fw)) -gt 4 ] || [ $((fh - 760)) -gt 4 ] || [ $((760 - fh)) -gt 4 ]; then
        echo "  FAIL settle: window ended at $final, more than 4 px from 1100x760"; fail=1
    fi
    [ -n "$settle" ] && [ "$settle" -ge 1 ] || { echo "  FAIL settle: no frame after the live resize ended"; fail=1; }
    [ "$mismatch" = 0 ] || { echo "  FAIL exactness: $mismatch natural-width hits disagreed with a direct measure"; fail=1; }
    if [ "$want_audited" = 1 ] && [ "$audited" -lt 100 ]; then echo "  FAIL exactness: the off-width rules were barely exercised ($audited hits)"; fail=1; fi
    if [ "$want_audited" = 1 ]; then
        [ "$interval" -ge 100 ] || { echo "  FAIL reuse: the fit interval served $interval hits on a fixture whose every assistant turn wraps"; fail=1; }
        [ "$misses" -lt "$interval" ] || { echo "  FAIL reuse: render-cache misses ($misses) are not under interval hits ($interval) -- wrapped messages are re-measuring per step"; fail=1; }
    fi
    [ -n "$smoke_sync" ] || { echo "  FAIL smoke: no synchronous smoke counter -- the backdrop's cost wasn't measured"; fail=1; }
    if [ -n "$smoke_sync" ] && [ "$smoke_sync" -gt 2 ]; then echo "  FAIL smoke: $smoke_sync synchronous smoke textures in one drag -- the field is being re-evaluated on the frame thread"; fail=1; fi
    [ "$smoke_async" -le 6 ] || { echo "  FAIL smoke: $smoke_async async smoke requests in one drag -- the size isn't being allowed to settle"; fail=1; }
    if [ "$want_audited" = 0 ] && [ -n "$cpu_p50" ]; then
        awk -v c="$cpu_p50" 'BEGIN { exit !(c > 8.0) }' && { echo "  FAIL smoke: live-resize cpu_p50 ${cpu_p50}ms is over the 8ms ceiling"; fail=1; }
    fi
    [ -n "$phases" ] || { echo "  FAIL catalog: no PHASES line -- the resize step wasn't measured whole"; fail=1; }
    [ -n "$presented" ] || { echo "  FAIL catalog: no PRESENTED line -- what the display showed wasn't measured"; fail=1; }
    if [ -n "$presented" ]; then
        local shown; shown=$(field "$presented" live_presented)
        [ -n "$shown" ] && [ "$shown" -gt 0 ] || { echo "  FAIL catalog: no drawable was presented during the drag"; fail=1; }
    fi
    [ -n "$counts_rebuild" ] && [ -n "$notify_rebuild" ] || { echo "  FAIL catalog: no catalog rebuild counters -- the post-frame work wasn't measured"; fail=1; }
    if [ -n "$counts_rebuild" ] && [ "$counts_rebuild" -gt 10 ]; then echo "  FAIL catalog: menu counts rebuilt $counts_rebuild times in one drag -- catalog work is back on the frame"; fail=1; fi
    if [ -n "$notify_rebuild" ] && [ "$notify_rebuild" -gt 10 ]; then echo "  FAIL catalog: notification transitions rebuilt $notify_rebuild times in one drag -- catalog work is back on the frame"; fail=1; fi
    [ -n "$layout_line" ] || { echo "  FAIL layout: no LAYOUT line -- layout against the window wasn't measured"; fail=1; }
    [ -n "$visual_line" ] || { echo "  FAIL layout: no VISUAL line -- the presented size wasn't measured"; fail=1; }
    if [ -n "$layout_line" ]; then
        local stale panel_err
        stale=$(field "$layout_line" stale); panel_err=$(field "$layout_line" panel_err)
        [ "$stale" = 0 ] || { echo "  FAIL layout: $stale live frames laid out at a stale size (panel_err=$panel_err)"; fail=1; }
    fi
    if [ -n "$visual_line" ]; then
        local size_err
        size_err=$(field "$visual_line" size_err_p50)
        awk -v e="${size_err:-99}" 'BEGIN { exit !(e > 1.0) }' && { echo "  FAIL layout: presented drawables are typically ${size_err}pt from the window -- the panels lag the frame"; fail=1; }
    fi
    return $fail
}

echo "=== hanabi resize-drive gate ==="
echo "  $EXE"
echo "  pattern $PATTERN (net zero: settles at 1100x760)"

if [ "$selftest" = 1 ]; then
    echo "  selftest: a log with no same-step draws must fail progression"
    # Caught by the same-step count. A real run supplies every other field,
    # so the only defect in the planted log is the one being tested.
    run_scene typical t2
    summary=$(grep -m1 '\[resize-drive\] SUMMARY' "$LOG" || true)
    syncd=$(field "$summary" sync_draws)
    if [ -z "$syncd" ] || [ "$syncd" -eq 0 ]; then
        echo "  selftest FAIL: the real arm had no same-step draws to plant against"
        rm -rf "$SCENE_HOME"; exit 1
    fi
    sed -i '' -E 's/sync_draws=[0-9]+/sync_draws=0/' "$LOG"
    if check_scene "typical, sync draws zeroed (planted)" 0; then
        echo "  selftest FAIL: the planted regression passed the gate"; rm -rf "$SCENE_HOME"; exit 1
    fi
    rm -rf "$SCENE_HOME"
    echo "  selftest PASS: the planted regression was caught"
    exit 0
fi

overall=0
run_scene typical t2
check_scene "typical thread (t2)" 0 || overall=1
rm -rf "$SCENE_HOME"
run_scene big rbig HANABI_BIG_TRANSCRIPT=1 HANABI_BIG_TURNS=918
check_scene "3,672-message fixture" 1 || overall=1
rm -rf "$SCENE_HOME"
if [ "$overall" -ne 0 ]; then echo "  resize-drive gate: FAIL"; exit 1; fi
echo "  resize-drive gate: PASS"
