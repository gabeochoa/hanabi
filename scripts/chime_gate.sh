#!/usr/bin/env bash
# The notification switches obey their readers, proven headlessly. The chime
# is not under the master: a copy that cannot hold a notification grant has
# no banners, so the cue is the only thing its reader has.
#
# The decision this asserts is the one the windowed frame makes: same
# notify::cue_for, same Settings, same native boundary. HANABI_CHIME_LOG makes
# that boundary append a line instead of playing, so the gate can count calls
# rather than listen for them.
#
# It asserts the DECISION and the CALL, because those are two different bugs: a
# reader that decides correctly and never reaches the boundary is as silent as
# one that decides wrong.
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT" || exit 2

EXE="$ROOT/output/hanabi.exe"
[ -x "$EXE" ] || { echo "chime-gate: $EXE not built" >&2; exit 2; }

STORE="$ROOT/hanabi/settings.json"
BACKUP=""
if [ -f "$STORE" ]; then
    BACKUP="$(mktemp)"
    cp "$STORE" "$BACKUP"
fi
LOG="$(mktemp)"
restore() {
    if [ -n "$BACKUP" ]; then cp "$BACKUP" "$STORE"; rm -f "$BACKUP";
    else rm -f "$STORE"; fi
    rm -f "$LOG"
}
trap restore EXIT

mkdir -p "$ROOT/hanabi"
rc=0
check() {
    local desc="$1" json="$2" spec="$3" want="$4" wantcalls="$5"
    printf '%s' "$json" > "$STORE"
    : > "$LOG"
    local out
    out="$(HANABI_CONFIG=/tmp/none_$$ HANABI_BACKEND=mock \
           HANABI_CHIME_LOG="$LOG" timeout 25 "$EXE" --chime-probe "$spec" \
           2>/dev/null | awk '{print $1}')"
    local calls
    calls="$(wc -l < "$LOG" | tr -d ' ')"
    if [ "$out" = "$want" ] && [ "$calls" = "$wantcalls" ]; then
        printf '  ok    %-34s %s (%s native call(s))\n' "$desc" "$out" "$calls"
    else
        printf '  FAIL  %-34s got %s/%s calls, want %s/%s\n' \
               "$desc" "$out" "$calls" "$want" "$wantcalls" >&2
        rc=1
    fi
}

echo "=== run-finished cue ==="
check "both on, run finished"   '{"notifications_enabled":true,"run_chime":true}'   finished chime  1
check "chime off"               '{"notifications_enabled":true,"run_chime":false}'  finished silent 0
check "notifications off"       '{"notifications_enabled":false,"run_chime":true}'  finished chime  1
check "both off"                '{"notifications_enabled":false,"run_chime":false}' finished silent 0
check "both on, thread blocked" '{"notifications_enabled":true,"run_chime":true}'   blocked  silent 0
echo "=== the thread's own tone (one store for chime and banner) ==="
check "chime off, thread picked bright" '{"notifications_enabled":true,"run_chime":false,"sound_override":{"probe":3}}' finished chime  1
check "chime on, thread silent"         '{"notifications_enabled":true,"run_chime":true,"sound_override":{"probe":-1}}' finished silent 0
check "a tone outlives the master"      '{"notifications_enabled":false,"run_chime":false,"sound_override":{"probe":4}}' finished chime  1

# The sub-agent filter, through the same product path: a child's transition is
# silent until the reader asks for it, and a top-level thread is never filtered.
probe_notify() {
    local desc="$1" json="$2" spec="$3" want="$4"
    printf '%s' "$json" > "$STORE"
    local out
    out="$(HANABI_CONFIG=/tmp/none_$$ HANABI_BACKEND=mock timeout 25 "$EXE" \
           --notify-probe "$spec" 2>/dev/null)"
    if [ "$out" = "$want" ]; then
        printf '  ok    %-34s %s\n' "$desc" "$out"
    else
        printf '  FAIL  %-34s got %s, want %s\n' "$desc" "$out" "$want" >&2
        rc=1
    fi
}

echo "=== sub-agent notifications ==="
probe_notify "sub-agents off, child blocks"  '{"notify_subagents":false}' child none
probe_notify "sub-agents on, child blocks"   '{"notify_subagents":true}'  child child
probe_notify "sub-agents off, parent blocks" '{"notify_subagents":false}' top   parent
probe_notify "sub-agents on, parent blocks"  '{"notify_subagents":true}'  top   parent
echo "=== by kind ==="
probe_notify "blocked switch off, parent blocks"   '{"notify_blocked":false}'  top          none
probe_notify "finished switch off, parent finishes" '{"notify_finished":false}' top-finished none
probe_notify "finished switch on, parent finishes"  '{"notify_finished":true}'  top-finished parent
probe_notify "waiting switch off, parent waits"     '{"notify_waiting":false}'  top-waiting  none
probe_notify "waiting switch on, parent waits"      '{"notify_waiting":true}'   top-waiting  parent

if [ "$rc" = 0 ]; then echo "notification-gate: PASS"; else echo "notification-gate: FAIL" >&2; fi
exit $rc
