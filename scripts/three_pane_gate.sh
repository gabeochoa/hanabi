#!/bin/bash
# ---------------------------------------------------------------------------
# Three panes of long, edit-bearing transcripts, scrolling, counted rather
# than timed.
#
# Every other perf gate shows one pane, and the fixture they share carried
# no tool_input at all, so neither could see the defect this exists for: the
# files-changed fold kept ONE memo slot, every pane evicted the previous
# pane's, and every frame re-parsed every edit's JSON and re-diffed its
# lines for every pane. On this load that was 50ms of a 56ms frame and
# 231,597 allocations a frame, which is a scroll arriving in discrete steps
# with nothing in between -- while the same fixture in one pane, or without
# edits, read about 5ms and looked healthy.
#
# It gates COUNTS, for the reason perf_transcript_slope.sh gives: this box is
# shared and a wall clock here measures the neighbours. The frame time is
# printed, never judged.
#
#   folds      composer.changes_folds over the whole run. A fold is owed when
#              a thread's edits change, not when a frame draws, so the count
#              is a handful however long the run is. The old build has no
#              counter and fails closed; one slot back would read thousands.
#   allocs     steady-state allocations a frame, the last soak bucket. The
#              fold's own signature, and the one number that also catches the
#              next per-frame whole-transcript walk nobody has written yet.
#   rows       ledger.rows, so a fixture that stopped loading the long thread
#              cannot pass by measuring a short one.
#
# Usage: scripts/three_pane_gate.sh [path-to-hanabi.exe]
# ---------------------------------------------------------------------------
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
EXE="${1:-output/hanabi.exe}"
[ -x "$EXE" ] || { echo "three_pane_gate: no binary at $EXE" >&2; exit 2; }

H="$(mktemp -d)"
trap 'rm -rf "$H"' EXIT
mkdir -p "$H/Library/Application Support/hanabi" "$H/cache"
cat > "$H/Library/Application Support/hanabi/settings.json" <<'J'
{"window_width":1800,"window_height":1100,"open_tabs":["rbig","rbigx1","rbigx2"],"active_tab":"rbigx1","tab_layout":{"groups":[{"tabs":["rbig"],"kept":[],"selected":"rbig"},{"tabs":["rbigx1"],"kept":[],"selected":"rbigx1"},{"tabs":["rbigx2"],"kept":[],"selected":"rbigx2"}],"active":"rbigx1","axis":"horizontal"},"theme":"dark","background":"smoke"}
J
LOG="$H/run.log"
env HOME="$H" HANABI_CONFIG="$H/none.json" HANABI_CACHE_DIR="$H/cache" TZ=UTC \
    HANABI_MOCK_NOW=1781524800 HANABI_TOKEN_FILE="$H/token.json" \
    HANABI_BACKEND=mock HANABI_BIG_TRANSCRIPT=1 HANABI_BIG_EVENTS=1 \
    HANABI_BIG_EDITS=1 HANABI_BIG_TURNS=150 HANABI_MOCK_SCALE=3 \
    HANABI_PROF=1 HANABI_WIN_W=1800 HANABI_WIN_H=1100 \
    HANABI_SOAK=300 HANABI_SOAK_EVERY=100 HANABI_SOAK_WARM_FRAMES=0 \
    HANABI_STRESS=read HANABI_STRESS_SETTLE=240 \
    HANABI_SOAK_MAX_RSS_KB_PER1K=999999 HANABI_SOAK_MAX_HEAP_KB_PER1K=999999 \
    HANABI_SOAK_MAX_MS_PER1K=999999 HANABI_SOAK_MAX_ENT_PER1K=999999 \
    HANABI_SOAK_MAX_BLOCK_SLOPE_PER1K=999999 HANABI_SOAK_MAX_GPU_KB_PER1K=999999 \
    timeout 300 "$EXE" --screenshot "$H/s.png" > "$LOG" 2>&1
RC=$?
echo "=== three-pane gate ==="
grep -E '^\[soak\] tail' "$LOG" | sed 's/^/  /'
if [ "$RC" -ne 0 ]; then echo "  FAIL exit $RC"; tail -5 "$LOG"; exit 1; fi

folds=$(grep -oE '\[prof\] composer\.changes_folds +[0-9]+' "$LOG" | awk '{print $3}' | head -1)
rows=$(grep -oE '\[prof\] ledger\.rows +[0-9]+' "$LOG" | awk '{print $3}' | head -1)
allocs=$(grep -oE 'allocs +[0-9.]+ /f' "$LOG" | tail -1 | awk '{print $2}')
printf '  folds=%s rows=%s allocs/frame=%s\n' "${folds:-none}" "${rows:-none}" "${allocs:-none}"
fail=0
[ -n "$rows" ] && [ "$rows" -ge 3000 ] || { echo "  FAIL did-run: ledger.rows=${rows:-none}, the long thread did not load"; fail=1; }
[ -n "$folds" ] && [ "$folds" -le 16 ] || { echo "  FAIL folds: ${folds:-none} files-changed folds in one run, limit 16 -- a pane is evicting another pane's memo, or a live row is refolding a thread"; fail=1; }
if [ -z "$allocs" ] || awk -v a="$allocs" 'BEGIN{exit !(a > 20000)}'; then
    echo "  FAIL allocs: ${allocs:-none} a frame, limit 20000 -- something walks a whole transcript a frame"
    fail=1
fi
[ "$fail" -eq 0 ] && echo "  three-pane gate: PASS" || echo "  three-pane gate: FAIL"
exit "$fail"
