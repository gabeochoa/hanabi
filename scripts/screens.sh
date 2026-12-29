#!/usr/bin/env bash
# ===========================================================================
# scripts/screens.sh  --  end-to-end screenshot harness for hanabi
#
# Captures a PNG of every screen / notable UI state the headless
# `--screenshot` path can reach, into an output dir (default
# /tmp/hanabi_screens). One command, review-them-all-at-once.
#
# WHAT IT DOES per state:
#   * writes the appropriate settings.json (window geometry / open_tabs /
#     active_tab / theme) into an ISOLATED HOME so it never depends on or
#     races the user's real config,
#   * runs the app headless (`--screenshot <png>`) with a per-shot timeout,
#     always pkill'ing any stray hanabi.exe afterward,
#   * verifies the PNG is exactly 1100x760.
#
# ISOLATION / SAFETY:
#   * The app resolves settings.json under $HOME/Library/Application Support/
#     hanabi (macOS). We run each capture with HOME pointed at a throwaway temp
#     dir, so we write OUR settings.json there and the app reads it there --
#     the user's real ~/Library/Application Support/hanabi/settings.json is
#     never touched by the render.
#   * DEFENSIVELY, per the harness contract, we ALSO back up the user's real
#     settings.json up front and restore it byte-for-byte on EXIT (trap),
#     asserting an md5 match. (With the temp-HOME isolation this is belt-and-
#     suspenders, but it guarantees the file is intact even if the isolation
#     ever regresses.)
#   * Mock backend is forced (HANABI_BACKEND=mock), and both the runtime
#     config and local endpoint file point at nonexistent paths,
#     so this never talks to a real backend and stays zero-config.
#
# HOVER STATES:
#   The headless capture has no mouse, so true hover states cannot arise from
#   hit-testing. We use a minimal, clearly test-only render hook
#   (src/test_hooks.h, gated behind the HANABI_TEST_HOVER env var -- a hard
#   no-op when unset) to FORCE one named widget into its hover branch for a
#   single capture. This lets us photograph e.g. a chat row's star-on-hover
#   and a hovered content tab.
#
#   Every screen the app can reach is covered: the smart views via HANABI_VIEW,
#   the folded sidebar via the persisted sidebar_collapsed setting, the
#   keypress-only overlays (settings / new task / device-code login) via
#   HANABI_TEST_OVERLAY and HANABI_AUTH_DEMO, and the transient states
#   (skeleton, thread-loading, load-older, thinking, streaming) via their
#   *_DEMO knobs. Add a state here rather than running the app by hand.
#
# EXIT: non-zero if any capture failed or produced a non-1100x760 PNG.
# ===========================================================================
set -u

# --- locate the worktree root (this script lives in <root>/scripts) ---------
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT" || { echo "cannot cd to repo root $ROOT" >&2; exit 2; }

EXE="$ROOT/output/hanabi.exe"
OUTDIR="${HANABI_SCREENS_OUT:-/tmp/hanabi_screens}"
SHOT_TIMEOUT="${HANABI_SHOT_TIMEOUT:-25}"   # seconds per capture
EXPECT_DIM="1100 x 760"

# HANABI_SCREENS_FILTER: extended regex; only matching state names are
# captured. The baseline suite (make validate-screenshots) passes the names it
# has baselines for so a three-screen check does not render all 32.
FILTER="${HANABI_SCREENS_FILTER:-}"

# `--list` prints the name of every state declared below, one per line, and
# exits without rendering anything. The baseline check needs it: validation
# only RE-captures the states that already have a baseline, so a state added
# here would otherwise never appear in a comparison and would go unnoticed
# forever. Listing is how the suite learns a screen exists before it has a
# baseline. It ignores HANABI_SCREENS_FILTER -- the point is the full set.
LIST_ONLY=0
[ "${1:-}" = "--list" ] && LIST_ONLY=1

listing() { [ "$LIST_ONLY" = "1" ]; }

screen_selected() {
    [ -z "$FILTER" ] && return 0
    printf '%s\n' "$1" | grep -Eq "$FILTER"
}

# Stray-render cleanup is scoped to THIS worktree's binary path: several
# checkouts capture on one machine at a time, and `pkill -f hanabi.exe` kills
# the other worktrees' renders mid-capture.
kill_own_renders() {
    pkill -9 -f "^$EXE" >/dev/null 2>&1
}

# Everything below this point is capture scaffolding -- a built binary, an
# output dir, the user's settings backed up, a throwaway HOME. `--list` needs
# none of it and must not have the side effects, so it skips the lot.
if ! listing; then

if [ ! -x "$EXE" ]; then
    echo "ERROR: $EXE not found or not executable. Build first (zig build)." >&2
    exit 2
fi

mkdir -p "$OUTDIR"
rm -f "$OUTDIR"/*.png 2>/dev/null

# --- real settings backup + guaranteed restore (trap EXIT) ------------------
REAL_SETTINGS="$HOME/Library/Application Support/hanabi/settings.json"
BACKUP=""
BACKUP_MD5=""
had_real=0
if [ -f "$REAL_SETTINGS" ]; then
    had_real=1
    BACKUP="$(mktemp /tmp/hanabi_settings_backup.XXXXXX)"
    cp -p "$REAL_SETTINGS" "$BACKUP"
    BACKUP_MD5="$(md5 -q "$BACKUP")"
    echo "backed up real settings.json (md5 $BACKUP_MD5) -> $BACKUP"
else
    echo "no real settings.json present; nothing to back up"
fi

# temp HOME used for isolated captures
ISO_HOME="$(mktemp -d /tmp/hanabi_iso_home.XXXXXX)"

cleanup() {
    # kill any stray render started by THIS worktree
    kill_own_renders
    # restore real settings byte-for-byte and assert md5 match
    if [ "$had_real" = "1" ]; then
        mkdir -p "$(dirname "$REAL_SETTINGS")"
        cp -p "$BACKUP" "$REAL_SETTINGS"
        local now
        now="$(md5 -q "$REAL_SETTINGS" 2>/dev/null || echo MISSING)"
        if [ "$now" = "$BACKUP_MD5" ]; then
            echo "restored real settings.json (md5 match $now)"
        else
            echo "WARNING: settings.json restore MISMATCH (expected $BACKUP_MD5 got $now)" >&2
        fi
        rm -f "$BACKUP"
    else
        # never existed -- make sure we didn't create one (we shouldn't have,
        # since we ran with an isolated HOME)
        if [ -f "$REAL_SETTINGS" ]; then
            echo "WARNING: a settings.json appeared at the real path though none existed; removing" >&2
            rm -f "$REAL_SETTINGS"
        fi
    fi
    rm -rf "$ISO_HOME"
}
trap cleanup EXIT

fi   # ! listing

# --- results accounting -----------------------------------------------------
FAILED=0
declare -a SUMMARY

# THE CAPTURE'S NOW, and its timezone.
#
# The mock seeds every stamp at now-N and the UI renders it against now, so an
# age reads "3h" on any day — but a DATE DIVIDER and a wall-clock stamp are
# absolute, and they move with the hour. Measured across three local hours on
# one machine and one build, 17 of these 35 states changed: every transcript
# screen gained or lost a date row as local midnight swept through the fixture.
# The set was reproducible for an hour or two after it was captured and rotted
# by the clock after that, which is why 28 of 30 baselines could fail on a tree
# that had not touched rendering.
#
# Pinning both ends removes it: HANABI_MOCK_NOW fixes the datum, and
# HANABI_CAPTURE_EPOCH fixes what the renderer measures it against
# (src/util/capture_clock.h) plus the frozen durations. TZ is pinned too, since
# a divider and a "14:05" are LOCAL, and a baseline should not belong to one
# machine's zone. Midday Monday keeps the fixture off a date boundary.
#
# Changing these three re-renders every screen: it is a baseline update, not a
# knob to tune.
export HANABI_CAPTURE_EPOCH="${HANABI_CAPTURE_EPOCH:-1781524800}"   # 2026-06-15 12:00:00Z
export HANABI_MOCK_NOW="$HANABI_CAPTURE_EPOCH"
export TZ="${HANABI_SHOT_TZ:-UTC}"
export HANABI_LOCALE="${HANABI_LOCALE:-en_US}"

# write settings.json into the isolated HOME
write_settings() {
    # $1 = json body
    local dir="$ISO_HOME/Library/Application Support/hanabi"
    mkdir -p "$dir"
    rm -rf "$ISO_HOME/cache"
    printf '%s\n' "$1" > "$dir/settings.json"
}

# capture NN_name  <settings-json>  [EXTRA_ENV...]
# EXTRA_ENV entries are KEY=VALUE strings exported only for this run.
capture() {
    local name="$1"; shift
    if listing; then printf '%s\n' "$name"; return 0; fi
    local json="$1"; shift
    screen_selected "$name" || return 0
    local png="$OUTDIR/${name}.png"
    rm -f "$png"
    write_settings "$json"

    # build env array
    local -a envv=(HOME="$ISO_HOME" HANABI_CACHE_DIR="$ISO_HOME/cache" HANABI_CONFIG="/tmp/none_$$" HANABI_SETTINGS_JSON="$ISO_HOME/no-such-endpoints.json" HANABI_BACKEND=mock HANABI_DISPLAY_VERSION=v0.2.0)
    local kv
    for kv in "$@"; do envv+=("$kv"); done

    # run backgrounded with a timeout; never foreground (5s shell cap)
    ( env "${envv[@]}" "$EXE" --screenshot "$png" >"$OUTDIR/${name}.log" 2>&1 ) &
    local pid=$!
    local i
    # Poll finely: a capture finishes in a few hundred milliseconds, and
    # a one-second sleep here meant every scene paid a second of wall
    # clock for the script to notice it was done.
    for ((i=0; i<SHOT_TIMEOUT*50; i++)); do
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.02
    done
    if kill -0 "$pid" 2>/dev/null; then
        kill -9 "$pid" 2>/dev/null
        echo "  TIMEOUT after ${SHOT_TIMEOUT}s"
    fi
    wait "$pid" 2>/dev/null
    kill_own_renders

    # verify
    local dim status
    if [ -f "$png" ]; then
        dim="$(/usr/bin/file "$png" | sed -nE 's/.*, ([0-9]+ x [0-9]+),.*/\1/p')"
        if [ "$dim" = "$EXPECT_DIM" ]; then
            status="OK"
        else
            status="BAD_DIM($dim)"; FAILED=1
        fi
    else
        dim="-"; status="MISSING"; FAILED=1
    fi
    printf '  %-22s %-14s %s\n' "$name" "$status" "$png"
    SUMMARY+=("$(printf '%-22s %-14s %s' "$name" "$status" "$png")")
}

capture_sized() {
    local name="$1"
    local dim="$2"
    shift 2
    local previous="$EXPECT_DIM"
    EXPECT_DIM="$dim"
    capture "$name" "$@"
    EXPECT_DIM="$previous"
}

listing || echo "=== capturing into $OUTDIR (timeout ${SHOT_TIMEOUT}s/shot) ==="

# ---------------------------------------------------------------------------
# States. NN prefix keeps them ordered on disk for at-a-glance review.
# ---------------------------------------------------------------------------

# Shorthand settings bodies. TABS opens three threads so the strip is real;
# NOTABS lands on the Home digest.
NOTABS_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark"}'
NOTABS_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"light"}'
PINNED_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","starred":["t9"]}'
ARCHIVED_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","archived":{"t3":true}}'
TABS_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t2","theme":"dark"}'
TABS_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t2","theme":"light"}'
TABS_T6='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t6","theme":"dark"}'
MANYTABS='{"window_width":1100,"window_height":760,"open_tabs":["t1","t2","t3","t4","t5","t6","t7","t8","t9","t10","r1","r2","r4","r5","r6","r7","r8","r9","r10","r11"],"active_tab":"r11","pinned_tabs":["r10","r11"],"theme":"dark"}'
SPLIT_EDGE_DARK='{"window_width":760,"window_height":620,"open_tabs":["t2","t6"],"active_tab":"t2","split_open":true,"split_ratio":0.5,"split_panes":["t2","t6"],"split_focused_pane":0,"theme":"dark"}'
SPLIT_EDGE_DARK_700='{"window_width":700,"window_height":620,"open_tabs":["t2","t6"],"active_tab":"t2","split_open":true,"split_ratio":0.5,"split_panes":["t2","t6"],"split_focused_pane":0,"theme":"dark"}'
NARROW_DARK='{"window_width":760,"window_height":620,"open_tabs":["t2","t6","t1"],"active_tab":"t2","theme":"dark"}'
NEWTHREAD_NARROW_DARK='{"window_width":760,"window_height":620,"open_tabs":["t2"],"active_tab":"t2","theme":"dark"}'
NEWTHREAD_SPLIT_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6"],"active_tab":"t2","split_open":true,"split_ratio":0.5,"split_panes":["t2","t6"],"split_focused_pane":0,"theme":"dark"}'
SHORT_DARK='{"window_width":1100,"window_height":300,"open_tabs":["t2"],"active_tab":"t2","theme":"dark"}'
NARROW_MANY='{"window_width":760,"window_height":620,"open_tabs":["t1","t2","t3","t4","t5","t6","t7","t8","t9","t10"],"active_tab":"t5","theme":"dark"}'
SETTINGS_NARROW='{"window_width":600,"window_height":500,"open_tabs":[],"active_tab":"","theme":"dark"}'
SET_APPEARANCE_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"appearance"}'
SET_APPEARANCE_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"light","settings_pane":"appearance"}'
SET_CHAT_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"chat"}'
SET_CHAT_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"light","settings_pane":"chat"}'
SET_NOTIF_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"notifications"}'
SET_STORAGE_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"storage"}'
SET_STORAGE_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"light","settings_pane":"storage"}'
SET_CONNECTION_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"connection"}'
SET_SHORTCUTS_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"shortcuts"}'
SET_SHORTCUTS_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"light","settings_pane":"shortcuts"}'
SET_NARROW_SHORTCUTS='{"window_width":600,"window_height":500,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"shortcuts"}'
SET_ABOUT_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"about"}'
SET_MODEL_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"model"}'
SET_COMMANDS_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"commands"}'
SET_COMPOSER_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"composer"}'
SET_SIDEBAR_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"sidebar"}'
SET_PERMISSIONS_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"permissions"}'
SET_STORE_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"store"}'
SET_LABS_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"labs"}'
SET_DEBUG_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"debug"}'
SET_SYNC_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"sync"}'
SET_COMPANION_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"companion"}'
SET_SEARCH_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"search","hide_sessions_matching":"kicker"}'
SET_VIEWS_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"custom-views"}'
SET_09_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"appearance","text_scale":0.9}'
SET_MIDWIDTH_CHAT='{"window_width":760,"window_height":620,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"chat"}'
SET_NARROW_STORAGE='{"window_width":600,"window_height":500,"open_tabs":[],"active_tab":"","theme":"dark","settings_pane":"storage"}'
SET_SPLIT_DARK='{"window_width":600,"window_height":500,"open_tabs":["t2","t6"],"active_tab":"t2","split_open":true,"split_ratio":0.5,"split_panes":["t2","t6"],"split_focused_pane":0,"theme":"dark","settings_pane":"chat","show_timestamps":false,"show_reasoning":false}'
SET_SPLIT_AFTER_DARK='{"window_width":760,"window_height":620,"open_tabs":["t2","t6"],"active_tab":"t2","split_open":true,"split_ratio":0.5,"split_panes":["t2","t6"],"split_focused_pane":0,"theme":"dark","show_timestamps":false,"show_reasoning":false}'
NARROW_SPLIT='{"window_width":760,"window_height":620,"open_tabs":["r8","t2"],"active_tab":"r8","split_open":true,"split_ratio":0.2,"split_panes":["r8","t2"],"theme":"dark","sidebar_collapsed":true}'
FOLDED='{"window_width":1100,"window_height":760,"open_tabs":["t2"],"active_tab":"t2","theme":"dark","sidebar_collapsed":true}'
SUBAGENTS_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark","subagent_sidebar_open":true}'
# The brake fixtures (HANABI_BRAKES_DEMO): bz1 frozen, bz2 replies-paused,
# bz3 waiting on you, bz4 archived on the server, bz5 halted.
# bz2 is the ACTIVE tab in 39/40 on purpose -- see the note by those captures.
BRAKES_NOTABS_DARK='{"window_width":1100,"window_height":760,"open_tabs":["bz2"],"active_tab":"bz2","theme":"dark"}'
BRAKES_NOTABS_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["bz2"],"active_tab":"bz2","theme":"light"}'
BRAKES_ARCHIVED_DARK='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"dark"}'
BRAKES_ARCHIVED_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":[],"active_tab":"","theme":"light"}'
BRAKES_FROZEN_DARK='{"window_width":1100,"window_height":760,"open_tabs":["bz1"],"active_tab":"bz1","theme":"dark"}'
BRAKES_FROZEN_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["bz1"],"active_tab":"bz1","theme":"light"}'
BRAKES_HALTED_DARK='{"window_width":1100,"window_height":760,"open_tabs":["bz5"],"active_tab":"bz5","theme":"dark"}'
BRAKES_HALTED_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["bz5"],"active_tab":"bz5","theme":"light"}'
BRAKES_TABS_DARK='{"window_width":1100,"window_height":760,"open_tabs":["bz1","bz3","bz2","t9","bz4","r11"],"active_tab":"bz3","theme":"dark"}'
BRAKES_TABS_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["bz1","bz3","bz2","t9","bz4","r11"],"active_tab":"bz3","theme":"light"}'
BRAKES_TABS_NARROW='{"window_width":760,"window_height":620,"open_tabs":["bz1","bz3","bz2","t9","bz4","r11"],"active_tab":"bz3","theme":"dark"}'
PLAN_SPLIT_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6"],"active_tab":"t2","split_open":true,"split_ratio":0.5,"split_panes":["t2","t6"],"split_focused_pane":0,"theme":"dark"}'

# --- Home digest ------------------------------------------------------------
capture 01_home_dark  "$NOTABS_DARK"
capture 02_home_light "$NOTABS_LIGHT"

# --- Transcript. t2 (Stars harvest, blocked, sub-agents running+done) active;
#     t6 (Backfill, 3 sub-agents) and t1 (Multi-tier, blocked) also open.
capture 03_transcript_dark  "$TABS_DARK"
capture 04_transcript_light "$TABS_LIGHT"
capture 05_transcript_t6_dark "$TABS_T6"

# --- HOVER STATES (test-only hook). Forces one widget's hover branch.
#  - a hovered UNSTARRED chat row revealing its faint hollow star. t2 is
#    unstarred in the mock (folder "stars"), so HANABI_TEST_HOVER=row:t2 shows
#    the hollow-star affordance a real mouse hover would reveal.
capture 06_hover_row_star_dark "$NOTABS_DARK" HANABI_TEST_HOVER=row:t2
#  - a hovered content TAB (non-active) showing the tab-hover background. With
#    t2 active, hovering t6 lights its hover bg.
capture 07_hover_tab_dark "$TABS_DARK" HANABI_TEST_HOVER=tab:t6
#  - a hovered sidebar FOOTER button: the chip sits 2 pt inside the band-tall
#    target on both axes (afterhours_gaps.md #111), not the whole target.
capture 07a_hover_footer_settings_dark "$NOTABS_DARK" HANABI_TEST_HOVER=footer:sb_settings_footer
capture 07b_update_ready_strip_dark "$NOTABS_DARK" HANABI_TEST_UPDATE_READY=1
capture 07m_faces_dark '{"window_width":1100,"window_height":760,"open_tabs":["t1"],"active_tab":"t1","theme":"dark","icon_set":"faces"}'
capture 07n_link_cards_dark "$NOTABS_DARK" HANABI_LINK_PREVIEW_DEMO=1 HANABI_OPEN=t1
capture 07o_space_settings_dark "$NOTABS_DARK" HANABI_MOCK_SPACE_FILING=t9:1000000000000001 HANABI_TEST_SPACE_SETTINGS=1000000000000001
#  - a hovered MESSAGE revealing its Copy action. m2 is the first assistant
#    message of t2, so the bar appears under its body.
capture 07b_hover_msg_copy_dark "$TABS_DARK" HANABI_TEST_HOVER=msg:m2
capture 07c_hover_user_actions_dark "$TABS_DARK" HANABI_TEST_HOVER=msg:m1
#  - the Quote button explaining itself on hover.
capture 07d_tooltip_msg_quote_dark "$TABS_DARK" HANABI_TEST_HOVER=msg:m2 HANABI_TEST_TIP=msg_quote_btn

# --- Smart views. HANABI_VIEW forces the landing view (no click needed).
capture 08_view_blocked_dark  "$NOTABS_DARK"  HANABI_VIEW=blocked
capture 09_view_review_dark   "$NOTABS_DARK"  HANABI_VIEW=review
capture 10_view_starred_dark  "$NOTABS_DARK"  HANABI_VIEW=starred
capture 10b_view_pinned_row_dark "$PINNED_DARK" HANABI_VIEW=starred
capture 11_view_archived_dark "$NOTABS_DARK"  HANABI_VIEW=archived
capture 11b_view_archived_row_dark "$ARCHIVED_DARK" HANABI_VIEW=archived
capture 12_view_blocked_light "$NOTABS_LIGHT" HANABI_VIEW=blocked

# --- Chat with no thread open: the welcome / start-a-conversation screen.
capture 13_chat_welcome_dark "$NOTABS_DARK" HANABI_VIEW=chat
capture 13a_chat_welcome_light "$NOTABS_LIGHT" HANABI_VIEW=chat
capture 13b_empty_transcript_dark "$TABS_DARK" HANABI_EMPTY_TRANSCRIPT_DEMO=1
capture 13c_empty_transcript_light "$TABS_LIGHT" HANABI_EMPTY_TRANSCRIPT_DEMO=1

# --- Sidebar folded to the icon rail (persisted setting, no Cmd+B needed).
capture 14_sidebar_folded_dark "$FOLDED"
capture 14b_subagent_sidebar_dark "$SUBAGENTS_DARK"

# --- Overlays that are otherwise keypress-only.
capture 15_settings_dark  "$NOTABS_DARK"  HANABI_TEST_OVERLAY=settings
capture 16_settings_light "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=settings
capture 15a_settings_appearance_dark  "$SET_APPEARANCE_DARK"  HANABI_TEST_OVERLAY=settings
capture 15b_settings_appearance_light "$SET_APPEARANCE_LIGHT" HANABI_TEST_OVERLAY=settings
capture 15c_settings_chat_dark        "$SET_CHAT_DARK"        HANABI_TEST_OVERLAY=settings
capture 15d_settings_chat_light       "$SET_CHAT_LIGHT"       HANABI_TEST_OVERLAY=settings
capture 15e_settings_notifications_dark "$SET_NOTIF_DARK"     HANABI_TEST_OVERLAY=settings
capture 15f_settings_storage_dark     "$SET_STORAGE_DARK"     HANABI_TEST_OVERLAY=settings
capture 15g_settings_storage_light    "$SET_STORAGE_LIGHT"    HANABI_TEST_OVERLAY=settings
capture 15h_settings_connection_dark  "$SET_CONNECTION_DARK"  HANABI_TEST_OVERLAY=settings
capture 15i_settings_shortcuts_dark   "$SET_SHORTCUTS_DARK"   HANABI_TEST_OVERLAY=settings
capture 15m_settings_shortcuts_light  "$SET_SHORTCUTS_LIGHT"  HANABI_TEST_OVERLAY=settings
capture 15j_settings_about_dark       "$SET_ABOUT_DARK"       HANABI_TEST_OVERLAY=settings
capture 15n_settings_model_dark       "$SET_MODEL_DARK"       HANABI_TEST_OVERLAY=settings
capture 15o_settings_commands_dark    "$SET_COMMANDS_DARK"    HANABI_TEST_OVERLAY=settings
capture 15p_settings_composer_dark    "$SET_COMPOSER_DARK"    HANABI_TEST_OVERLAY=settings
capture 15q_settings_sidebar_dark     "$SET_SIDEBAR_DARK"     HANABI_TEST_OVERLAY=settings
capture 15r_settings_permissions_dark "$SET_PERMISSIONS_DARK" HANABI_TEST_OVERLAY=settings HANABI_TEST_PERMISSIONS=allowed
capture 15s_settings_labs_dark        "$SET_LABS_DARK"        HANABI_TEST_OVERLAY=settings HANABI_MOCK_SYNCED_QR=1
capture 15t_settings_debug_dark       "$SET_DEBUG_DARK"       HANABI_TEST_OVERLAY=settings
capture 15u_settings_sync_dark        "$SET_SYNC_DARK"        HANABI_TEST_OVERLAY=settings
capture 15v_settings_companion_dark   "$SET_COMPANION_DARK"   HANABI_TEST_OVERLAY=settings
capture 15w_settings_search_dark      "$SET_SEARCH_DARK"      HANABI_TEST_OVERLAY=settings
capture 15x_settings_views_dark       "$SET_VIEWS_DARK"       HANABI_TEST_OVERLAY=settings
capture 15y_settings_appearance_09    "$SET_09_DARK"          HANABI_TEST_OVERLAY=settings
capture 15z_settings_store_dark       "$SET_STORE_DARK"       HANABI_TEST_OVERLAY=settings
capture_sized 15k_settings_split_dark "600 x 500" "$SET_SPLIT_DARK" HANABI_WIN_W=600 HANABI_WIN_H=500 HANABI_TEST_OVERLAY=settings HANABI_OPEN=t2 HANABI_SPLIT=t6
capture_sized 15l_settings_split_applied_dark "760 x 620" "$SET_SPLIT_AFTER_DARK" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_OPEN=t2 HANABI_SPLIT=t6
capture 17_newtask_dark    "$NOTABS_DARK"  HANABI_TEST_OVERLAY=composer
capture 17d_newtask_light  "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=composer
# The one New Thread surface, at the width where the composer goes compact
# (the Attach pill becomes a + inside the field) and inside a split, where it
# belongs to the FOCUSED pane and the other half keeps its thread.
capture_sized 17g_newthread_narrow_dark "760 x 620" "$NEWTHREAD_NARROW_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_TEST_OVERLAY=composer
capture_sized 17h_newthread_split_dark "1100 x 760" "$NEWTHREAD_SPLIT_DARK" \
    HANABI_OPEN=t2 HANABI_SPLIT=t6 HANABI_TEST_OVERLAY=composer
# A create the server refused: the exact prompt, the reason, and a Retry --
# the state that used to be a silently emptied box.
capture 17i_newthread_create_failed_dark "$NOTABS_DARK" \
    HANABI_KICKOFF_DEMO="the prompt a refused create must not eat" \
    HANABI_MOCK_CREATE_FAIL=rejected
capture 17j_newthread_create_failed_light "$NOTABS_LIGHT" \
    HANABI_KICKOFF_DEMO="the prompt a refused create must not eat" \
    HANABI_MOCK_CREATE_FAIL=rejected
# The create IN FLIGHT: the strip dimmed and locked, with the draft kept. The
# frame hold is what makes the state photographable at all -- the mock answers
# instantly and a scripted run advances frames, not the clock.
capture 17k_newthread_creating_dark "$NOTABS_DARK" \
    HANABI_KICKOFF_DEMO="a create that is still in flight" \
    HANABI_MOCK_CREATE_DELAY_FRAMES=400
capture 17b_shortcuts_dark  "$NOTABS_DARK"  HANABI_TEST_OVERLAY=shortcuts
capture 17c_shortcuts_light "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=shortcuts
capture 17e_shortcut_recorder_dark  "$NOTABS_DARK"  HANABI_TEST_OVERLAY=shortcuts-recording
capture 17f_shortcut_recorder_light "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=shortcuts-recording
capture 18_auth_dark       "$NOTABS_DARK"  HANABI_AUTH_DEMO=1
capture 18a_auth_light     "$NOTABS_LIGHT" HANABI_AUTH_DEMO=1
capture 18b_palette_dark   "$NOTABS_DARK"  HANABI_TEST_OVERLAY=palette
capture 18c_palette_light  "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=palette
capture 18d_palette_empty_dark "$NOTABS_DARK" HANABI_PALETTE_DEMO=term:zzzz
capture 18e_palette_empty_light "$NOTABS_LIGHT" HANABI_PALETTE_DEMO=term:zzzz
capture 18b2_palette_typed_dark "$NOTABS_DARK" HANABI_PALETTE_DEMO=decision
capture 18c2_palette_typed_light "$NOTABS_LIGHT" HANABI_PALETTE_DEMO=decision
capture 18f_search_dark "$NOTABS_DARK" HANABI_XSEARCH_DEMO=decision
capture 18g_search_light "$NOTABS_LIGHT" HANABI_XSEARCH_DEMO=decision
capture 18h_search_empty_dark "$NOTABS_DARK" HANABI_XSEARCH_DEMO=zzzz-no-match
capture 18i_search_empty_light "$NOTABS_LIGHT" HANABI_XSEARCH_DEMO=zzzz-no-match
capture 18j_model_picker_dark "$TABS_DARK" HANABI_TEST_OVERLAY=model
capture 18k_model_picker_light "$TABS_LIGHT" HANABI_TEST_OVERLAY=model
capture 18n_slash_menu_dark "$TABS_DARK" HANABI_TEST_OVERLAY=slash
capture 18o_slash_menu_light "$TABS_LIGHT" HANABI_TEST_OVERLAY=slash
capture 18p_context_menu_dark "$NOTABS_DARK" HANABI_TEST_OVERLAY=row-menu
capture 18q_context_menu_light "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=row-menu
capture 18p2_tab_menu_dark "$TABS_DARK" HANABI_TEST_OVERLAY=tab-menu
capture 18q2_tab_menu_light "$TABS_LIGHT" HANABI_TEST_OVERLAY=tab-menu
capture 18x_tooltip_dark "$TABS_DARK" HANABI_TEST_TIP=composer_attach
capture 18y_tooltip_light "$TABS_LIGHT" HANABI_TEST_TIP=composer_attach
capture 18z_tooltip_tab_close_dark "$TABS_DARK" HANABI_TEST_TIP=tab_close
capture 18z2_tooltip_sidebar_footer_dark "$TABS_DARK" HANABI_TEST_TIP=sb_settings_footer
capture 18aa_menu_pressed_dark "$NOTABS_DARK" HANABI_TEST_OVERLAY=row-menu HANABI_TEST_PRESS=row_menu_archive
capture 18ab_menu_pressed_light "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=row-menu HANABI_TEST_PRESS=row_menu_archive
capture 18ac_menu_disabled_dark "$NOTABS_DARK" HANABI_TEST_OVERLAY=row-menu HANABI_MOCK_NO_RENAME=1 HANABI_MOCK_NO_FORK=1
capture 18ad_menu_disabled_light "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=row-menu HANABI_MOCK_NO_RENAME=1 HANABI_MOCK_NO_FORK=1
capture_sized 18ak_model_picker_narrow_dark "760 x 620" "$NARROW_DARK" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_TEST_OVERLAY=model
capture_sized 18am_slash_menu_narrow_dark "760 x 620" "$NARROW_DARK" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_TEST_OVERLAY=slash
capture_sized 18an_model_picker_split_dark "760 x 620" "$NARROW_SPLIT" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_OPEN=r8 HANABI_SPLIT=t2 HANABI_TEST_OVERLAY=model
capture_sized 18ao_slash_menu_split_dark "760 x 620" "$NARROW_SPLIT" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_OPEN=r8 HANABI_SPLIT=t2 HANABI_TEST_OVERLAY=slash
capture 18aq_turn_pressed_dark "$TABS_DARK" HANABI_TEST_PRESS=asst_turn HANABI_OPEN=t2
capture 18ar_sidebar_icon_pressed_dark "$NOTABS_DARK" HANABI_TEST_PRESS=sb_new
capture_sized 18ai_menu_split_dark "760 x 620" "$NARROW_SPLIT" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_OPEN=r8 HANABI_SPLIT=t2 HANABI_TEST_OVERLAY=row-menu
capture_sized 18aj_pressed_split_dark "760 x 620" "$NARROW_SPLIT" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_OPEN=r8 HANABI_SPLIT=t2 HANABI_TEST_OVERLAY=row-menu HANABI_TEST_PRESS=row_menu_archive
capture_sized 18ae_menu_narrow_dark "760 x 620" "$NARROW_DARK" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_TEST_OVERLAY=row-menu
capture_sized 18af_tooltip_narrow_split_dark "760 x 620" "$NARROW_SPLIT" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_OPEN=r8 HANABI_SPLIT=t2 HANABI_TEST_TIP=composer_attach
capture 18r_toast_dark "$NOTABS_DARK" HANABI_TEST_OVERLAY=toast
capture 18s_toast_light "$NOTABS_LIGHT" HANABI_TEST_OVERLAY=toast
capture 18t_auth_failed_dark "$NOTABS_DARK" HANABI_AUTH_DEMO=failed
capture 18u_auth_failed_light "$NOTABS_LIGHT" HANABI_AUTH_DEMO=failed
capture 18v_transcript_error_dark "$TABS_DARK" 'HANABI_TRANSCRIPT_ERROR_DEMO=The conversation could not be refreshed.'
capture 18w_transcript_error_light "$TABS_LIGHT" 'HANABI_TRANSCRIPT_ERROR_DEMO=The conversation could not be refreshed.'

# --- Tab strip under pressure: ten open tabs (overflow / shrink-to-fit).
capture 19_many_tabs_dark "$MANYTABS"

# --- Long transcript (perf fixture) + every tool row pre-expanded.
capture 20_big_transcript_dark "$TABS_DARK" HANABI_BIG_TRANSCRIPT=1 HANABI_OPEN=rbig
capture 21_tools_expanded_dark "$TABS_DARK" HANABI_EXPAND=1
capture 21b_tools_expanded_detail_dark "$TABS_DARK" HANABI_FOLD_DEMO=1 HANABI_OPEN=rfold HANABI_EXPAND=1
capture 22_split_view_dark     "$TABS_DARK" HANABI_OPEN=t2 HANABI_SPLIT=t6

# --- Transient states: the ones a user only sees for a second.
capture 23_skeleton_dark      "$NOTABS_DARK" HANABI_SKELETON_DEMO=1
capture 24_thread_loading_dark "$TABS_DARK"  HANABI_LOADING_DEMO=1
capture 25_load_older_dark    "$TABS_DARK"   HANABI_OLDER_DEMO=1
capture 26_thinking_dark      "$TABS_DARK"   HANABI_THINK_DEMO=1
# 27 holds a rich reply mid-stream, inside its code fence, with the table
# above it settled and the caret after the last word that arrived. Without
# the token cap this state photographed a finished reply, footer and all,
# so it could not catch a streaming regression of any kind. The same pair
# is the capture knob for a mid-stream rich reply anywhere else:
#   HANABI_STREAM_DEMO="show the rich stream" HANABI_STREAM_DEMO_MAXTOKENS=46
# Smaller caps stop inside the bold phrase (4), the link (9), the table
# separator (20) and a body row (36).
capture 27_streaming_dark     "$TABS_DARK"   HANABI_STREAM_DEMO="show the rich stream" HANABI_STREAM_DEMO_MAXTOKENS=46

# --- Composer focused (caret + focus ring).
capture 28_composer_focus_dark "$TABS_DARK" HANABI_TEST_FOCUS_COMPOSER=1

# --- Find in conversation, with matches highlighted.
capture 29_find_dark  "$TABS_DARK"  HANABI_FIND_DEMO=ledger
capture 30_find_light "$TABS_LIGHT" HANABI_FIND_DEMO=ledger

# --- A run of transcript text selected.
capture 31_selection_dark "$TABS_DARK" 'HANABI_SELECT_DEMO=4,810 match to the cent'

# --- Reopening a thread that gained messages while you were away.
capture 32_new_messages_dark "$NOTABS_DARK" HANABI_BIG_TRANSCRIPT=1 HANABI_OPEN=rbig HANABI_UNREAD_DEMO=4

capture_sized 33_narrow_dark "760 x 620" "$NARROW_DARK" HANABI_WIN_W=760 HANABI_WIN_H=620
capture_sized 34_narrow_many_tabs_dark "760 x 620" "$NARROW_MANY" HANABI_WIN_W=760 HANABI_WIN_H=620
capture_sized 35_settings_narrow_dark "600 x 500" "$SETTINGS_NARROW" HANABI_WIN_W=600 HANABI_WIN_H=500 HANABI_TEST_OVERLAY=settings
capture_sized 35b_settings_midwidth_chat_dark "760 x 620" "$SET_MIDWIDTH_CHAT" HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_TEST_OVERLAY=settings
capture_sized 35a_settings_narrow_storage_dark "600 x 500" "$SET_NARROW_STORAGE" HANABI_WIN_W=600 HANABI_WIN_H=500 HANABI_TEST_OVERLAY=settings
capture_sized 35c_settings_narrow_shortcuts_dark "600 x 500" "$SET_NARROW_SHORTCUTS" HANABI_WIN_W=600 HANABI_WIN_H=500 HANABI_TEST_OVERLAY=settings
capture_sized 36_shortcuts_narrow_dark "600 x 500" "$SETTINGS_NARROW" HANABI_WIN_W=600 HANABI_WIN_H=500 HANABI_TEST_OVERLAY=shortcuts
capture_sized 37_narrow_split_dark "760 x 620" "$NARROW_SPLIT" HANABI_WIN_W=760 HANABI_WIN_H=620
capture 38_workspace_groups_dark "$NOTABS_DARK" HANABI_FOLDER_DEMO=1

# --- Brakes and the two new marks (HANABI_BRAKES_DEMO). Six fixture threads:
#     bz1 frozen on the catalog row, bz2 replies-paused (attach only -- no
#     catalog row can carry that key), bz3 waiting on you, bz4 archived by the
#     server, bz5 halted by an ancestor, and bz6 frozen ONLY on the attach
#     while its row still reads as running -- the freeze-between-polls race.
#     Eleven captures, 39-49:
#
#  39/40 — the SIDEBAR MARKS, dark and light, where the freeze, the pause and
#          the plain wait each wear a mark of their own. Before this they were
#          a bang, a dot and a bang.
#          bz2 is the ACTIVE tab on purpose: `channel_replies_paused` is an
#          attach-only key that no catalog row can carry, so the pause mark is
#          only real once the thread has been opened. Opening it is what makes
#          this capture evidence of the shipped path (attach ->
#          apply_attach_brakes -> the catalog row the sidebar reads) rather
#          than of a fixture that set a field the wire never sends.
#  41/42 — the frozen COMPOSER, dark and light: it says why and refuses.
#  43/44 — the halted composer, dark and light, which warns and still takes a
#          draft. Separate from 41/42 because "which brake refuses" is the
#          distinction the wave turns on and one picture cannot hold both.
#  45/46 — the TAB STRIP carrying status, dark and light, which it never did
#          before. Six tabs so the marks sit side by side: bz1 frozen, bz3
#          waiting (the active one), t9 working, bz4 -- which is tagged Done
#          and so draws the green TICK, not nothing -- and r11, a genuinely
#          IDLE thread, which is the one tab that correctly draws no mark at
#          all. `status_shows_on_tab` in tests/e2e/test_e2e.cpp pins that rule.
#          bz2 is open too and draws NO mark here, which is also correct: its
#          pause is attach-only and only the active tab is attached. 39/40 are
#          where the pause mark is shown, with bz2 active.
#     47 — the same strip at 760x620, where the tabs are at their narrowest.
#          Its right edge shows a CLIPPED tab: one × for the last whole tab and
#          one for the clipped one, whose × is deliberately clamped inside the
#          edge ("a tab you can see is a tab you can close" -- tab_bar_system.h,
#          and the same pair is in the pre-wave 34 baseline, so it is not this
#          wave's). What IS this wave's is that the clipped tab draws no status
#          mark: on a sliver the left-gutter mark lands beside the previous
#          tab's chrome and reads as a stray glyph. This capture is the
#          assertion for both halves.
#  48/49 — the ARCHIVED view, dark and light: bz4 carries only the server's
#          `archived_at_unix_ms` and no local override, so its presence here is
#          the whole proof that a thread archived elsewhere reads as archived.
capture 39_brakes_sidebar_dark  "$BRAKES_NOTABS_DARK"  HANABI_BRAKES_DEMO=1
capture 40_brakes_sidebar_light "$BRAKES_NOTABS_LIGHT" HANABI_BRAKES_DEMO=1
capture 41_frozen_composer_dark  "$BRAKES_FROZEN_DARK"  HANABI_BRAKES_DEMO=1
capture 42_frozen_composer_light "$BRAKES_FROZEN_LIGHT" HANABI_BRAKES_DEMO=1
capture 43_halted_composer_dark  "$BRAKES_HALTED_DARK"  HANABI_BRAKES_DEMO=1
capture 44_halted_composer_light "$BRAKES_HALTED_LIGHT" HANABI_BRAKES_DEMO=1
capture 45_tab_status_dark  "$BRAKES_TABS_DARK"  HANABI_BRAKES_DEMO=1
capture 46_tab_status_light "$BRAKES_TABS_LIGHT" HANABI_BRAKES_DEMO=1
capture_sized 47_tab_status_narrow_dark "760 x 620" "$BRAKES_TABS_NARROW" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_BRAKES_DEMO=1
capture 48_server_archived_dark  "$BRAKES_ARCHIVED_DARK"  HANABI_BRAKES_DEMO=1 HANABI_VIEW=archived
capture 49_server_archived_light "$BRAKES_ARCHIVED_LIGHT" HANABI_BRAKES_DEMO=1 HANABI_VIEW=archived

capture 50_plan_goal_dark "$TABS_DARK" HANABI_PLAN_DEMO=1 HANABI_TEST_OVERLAY=plan
capture 51_plan_goal_light "$TABS_LIGHT" HANABI_PLAN_DEMO=1 HANABI_TEST_OVERLAY=plan
capture_sized 52_plan_goal_narrow_dark "760 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_PLAN_DEMO=1 HANABI_TEST_OVERLAY=plan
capture 53_plan_goal_split_dark "$PLAN_SPLIT_DARK" HANABI_PLAN_DEMO=1 HANABI_TEST_OVERLAY=plan
capture 54_plan_cancelled_blocked_dark "$TABS_DARK" HANABI_PLAN_DEMO=blocked HANABI_TEST_OVERLAY=plan

capture 55_ask_card_dark  "$TABS_DARK"  HANABI_ASK_DEMO=1
capture 56_ask_card_light "$TABS_LIGHT" HANABI_ASK_DEMO=1
capture_sized 57_ask_card_narrow_dark "760 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_ASK_DEMO=1
capture 58_ask_card_split_dark "$PLAN_SPLIT_DARK" HANABI_ASK_DEMO=1
capture 59_ask_approval_dark   "$TABS_DARK"       HANABI_ASK_DEMO=approval
capture_sized 60_ask_full_form_narrow_dark "760 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_ASK_DEMO=big
capture 61_ask_long_approval_dark "$TABS_DARK" HANABI_ASK_DEMO=longapproval
capture_sized 65_ask_two_questions_narrow_dark "487 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=487 HANABI_WIN_H=620 HANABI_ASK_DEMO=two
capture_sized 66_ask_two_questions_tiny_dark "340 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=340 HANABI_WIN_H=620 HANABI_ASK_DEMO=two
capture_sized 67_split_at_the_narrow_edge_dark "760 x 620" "$SPLIT_EDGE_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620
capture_sized 68_split_below_the_edge_dark "700 x 620" "$SPLIT_EDGE_DARK_700" \
    HANABI_WIN_W=700 HANABI_WIN_H=620
capture_sized 64_ask_wrapped_options_narrow_dark "487 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=487 HANABI_WIN_H=620 HANABI_ASK_DEMO=1
capture 63_ask_unanswerable_backend_dark "$TABS_DARK" \
    HANABI_ASK_DEMO=approval HANABI_ASK_NO_RESOLVE=1
capture_sized 62_ask_with_attachment_narrow_dark "760 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_ASK_DEMO=big \
    HANABI_ATTACH_DEMO="$ROOT/resources/icons/icons.png"
capture_sized 69_ask_too_short_approval_dark "1100 x 300" "$SHORT_DARK" \
    HANABI_WIN_W=1100 HANABI_WIN_H=300 HANABI_ASK_DEMO=longapproval

capture 70_attachments_dark "$TABS_DARK" \
    "HANABI_DROP_TEST=$ROOT/tests/fixtures/attachments/sample.png;$ROOT/tests/fixtures/attachments/sample.md;$ROOT/tests/fixtures/attachments/sample.pdf"
capture 71_attachments_light "$TABS_LIGHT" \
    "HANABI_DROP_TEST=$ROOT/tests/fixtures/attachments/sample.png;$ROOT/tests/fixtures/attachments/sample.md;$ROOT/tests/fixtures/attachments/sample.pdf"
capture_sized 72_attachments_narrow_dark "760 x 620" "$NARROW_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 \
    "HANABI_DROP_TEST=$ROOT/tests/fixtures/attachments/sample.png;$ROOT/tests/fixtures/attachments/sample.md;$ROOT/tests/fixtures/attachments/sample.txt;$ROOT/tests/fixtures/attachments/sample.pdf"
capture 73_attachments_split_dark "$PLAN_SPLIT_DARK" \
    "HANABI_DROP_TEST=$ROOT/tests/fixtures/attachments/sample.png;$ROOT/tests/fixtures/attachments/sample.pdf"

capture 74_attach_refused_dark \
    '{"window_width":1100,"window_height":760,"open_tabs":["t2","t3"],"active_tab":"t3","theme":"dark"}' \
    HANABI_MOCK_REFUSE=t3

# --- 75-79: the compaction divider ------------------------------------------
# t1 with its earlier messages summarized (HANABI_COMPACT_DEMO=1): the marker
# is a rule–label–rule below the last bubble, folded; `open` shows the summary
# behind it. 78 is the round IN FLIGHT: the stream demo sends a prompt the mock
# answers with a compaction round held open (anchored 3m 01s before the pinned
# clock, at 9,900 tokens), so the divider counts against the frozen epoch and
# photographs "3m 01s · 9.9k tokens".
COMPACT_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t1","theme":"dark"}'
COMPACT_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t1","theme":"light"}'
COMPACT_NARROW_DARK='{"window_width":760,"window_height":620,"open_tabs":["t2","t6","t1"],"active_tab":"t1","theme":"dark"}'
capture 75_compaction_divider_dark  "$COMPACT_DARK"  HANABI_COMPACT_DEMO=1
capture 76_compaction_divider_light "$COMPACT_LIGHT" HANABI_COMPACT_DEMO=1
capture 77_compaction_summary_open_dark "$COMPACT_DARK" HANABI_COMPACT_DEMO=open
capture 78_compaction_running_dark "$TABS_DARK" \
    HANABI_STREAM_DEMO="compact the context" HANABI_MOCK_COMPACT_HOLD_MS=8000
capture_sized 79_compaction_summary_open_narrow_dark "760 x 620" "$COMPACT_NARROW_DARK" \
    HANABI_WIN_W=760 HANABI_WIN_H=620 HANABI_COMPACT_DEMO=open

ARTIFACT_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t1","theme":"dark"}'
ARTIFACT_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t1","theme":"light"}'
capture 80_artifact_rows_dark  "$ARTIFACT_DARK"  HANABI_ARTIFACT_DEMO=1
capture 81_artifact_rows_light "$ARTIFACT_LIGHT" HANABI_ARTIFACT_DEMO=1
capture 82_artifact_viewer_open_dark "$ARTIFACT_DARK" HANABI_ARTIFACT_DEMO=open

# Station layout (iss-xxxx): workspace bar + session chips above the tabs.
STATION_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t2","theme":"dark","station_layout":true,"workspaces_json":"{\"active\":0,\"workspaces\":[{\"name\":\"Reviews\",\"sessions\":[\"t2\",\"t6\"]},{\"name\":\"THWWW\",\"sessions\":[\"t1\"]}]}"}'
capture 83_station_workspace_dark "$STATION_DARK"

# Design-token evidence. 98 guarantees a fence, table, and quote in one turn,
# with a light pair because code colours derive differently there. Hanabi
# doesn't draw blockquote furniture yet, so the quote arrives as prose and the
# state will catch that lane's work when it lands. 100 is the only state wide
# enough to catch a wrong Fit slope.
TOKEN_DARK='{"window_width":1100,"window_height":760,"open_tabs":["rtokens"],"active_tab":"rtokens","theme":"dark"}'
TOKEN_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["rtokens"],"active_tab":"rtokens","theme":"light"}'
capture 98_transcript_code_table_quote_dark "$TOKEN_DARK" HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rtokens
capture 98_transcript_code_table_quote_light "$TOKEN_LIGHT" HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rtokens
WIDE_DARK='{"window_width":1920,"window_height":1080,"open_tabs":["rwide"],"active_tab":"rwide","theme":"dark"}'
capture_sized 100_transcript_wide_fit_dark "1920 x 1080" "$WIDE_DARK" \
    HANABI_WIN_W=1920 HANABI_WIN_H=1080 HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rwide

# Shell evidence: nested tree, Multiplex, flat backdrop-off probes, queue,
# slash. Fresh-install defaults apart from the state each name says.
FLAT_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t2","theme":"dark","background":"off"}'
FLAT_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t2","theme":"light","background":"off"}'
capture 121_shell_nested_dark "$TABS_DARK" HANABI_OPEN=t2 HANABI_SHELL_DEMO=nested
capture 122_shell_nested_light "$TABS_LIGHT" HANABI_OPEN=t2 HANABI_SHELL_DEMO=nested
capture 123_shell_multiplex_dark "$TABS_DARK" HANABI_OPEN=t2 HANABI_SHELL_DEMO=multiplex
capture 124_shell_multiplex_light "$TABS_LIGHT" HANABI_OPEN=t2 HANABI_SHELL_DEMO=multiplex
capture 125_shell_flat_dark "$FLAT_DARK" HANABI_OPEN=t2 HANABI_SPLIT=t6
capture 126_shell_flat_light "$FLAT_LIGHT" HANABI_OPEN=t2 HANABI_SPLIT=t6
capture 127_composer_queue_dark "$TABS_DARK" HANABI_OPEN=t2 HANABI_QUEUE_DEMO=1
capture 128_slash_menu_dark "$TABS_DARK" HANABI_OPEN=t2 HANABI_TEST_OVERLAY=slash
capture 129_slash_menu_light "$TABS_LIGHT" HANABI_OPEN=t2 HANABI_TEST_OVERLAY=slash
capture 151_composer_queue_light "$TABS_LIGHT" HANABI_OPEN=t2 HANABI_QUEUE_DEMO=1
capture 152_slash_fast_dark "$TABS_DARK" HANABI_OPEN=t2 HANABI_TEST_OVERLAY=slash HANABI_SLASH_DEMO=/fa
capture 153_slash_fast_light "$TABS_LIGHT" HANABI_OPEN=t2 HANABI_TEST_OVERLAY=slash HANABI_SLASH_DEMO=/fa
capture 154_slash_skill_dark "$TABS_DARK" HANABI_OPEN=t2 HANABI_TEST_OVERLAY=slash HANABI_SLASH_DEMO=/code

# Sidebar evidence: the carved list at the preview's geometry. Status is
# explicit because a hand-written settings file is an existing install;
# the pinned and archived rows make Pinned and the paged Archived section
# real in the same frame as Needs you and Recents.
SB_STATUS_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2"],"active_tab":"t2","theme":"dark","session_grouping":"status","starred":["t9"],"archived":{"t3":true},"background":"off"}'
SB_STATUS_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["t2"],"active_tab":"t2","theme":"light","session_grouping":"status","starred":["t9"],"archived":{"t3":true},"background":"off"}'
SB_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t2"],"active_tab":"t2","theme":"dark","session_grouping":"status","starred":["t9"],"archived":{"t3":true}}'
SB_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["t2"],"active_tab":"t2","theme":"light","session_grouping":"status","starred":["t9"],"archived":{"t3":true}}'
capture 130_sidebar_status_dark "$SB_STATUS_DARK" HANABI_OPEN=t2
capture 131_sidebar_status_light "$SB_STATUS_LIGHT" HANABI_OPEN=t2
capture 132_sidebar_home_dark "$SB_DARK" HANABI_OPEN=t2
capture 133_sidebar_home_light "$SB_LIGHT" HANABI_OPEN=t2
capture 134_sidebar_blocked_dark "$SB_DARK" HANABI_VIEW=blocked
capture 135_sidebar_archived_dark "$SB_DARK" HANABI_VIEW=archived
capture 136_sidebar_snoozed_dark "$SB_DARK" HANABI_VIEW=snoozed HANABI_MOCK_SNOOZES=t6:1781528400:1781524740,t7:1781528400:1781524740
capture 137_sidebar_automations_dark "$SB_DARK" HANABI_VIEW=automations HANABI_MOCK_AUTOMATION=r9,t5
capture 138_sidebar_spaces_dark "$SB_DARK" HANABI_VIEW=spaces HANABI_MOCK_SPACE_FILING=t9:1000000000000001,t5:2200000000000001
capture 139_sidebar_rail_dark '{"window_width":1100,"window_height":760,"open_tabs":["t2"],"active_tab":"t2","theme":"dark","sidebar_collapsed":true}' HANABI_OPEN=t2
capture 140_sidebar_rail_light '{"window_width":1100,"window_height":760,"open_tabs":["t2"],"active_tab":"t2","theme":"light","sidebar_collapsed":true}' HANABI_OPEN=t2
capture 141_sidebar_multiplex_dark "$SB_DARK" HANABI_OPEN=t2 HANABI_SHELL_DEMO=multiplex
capture 142_sidebar_search_dark "$SB_DARK" HANABI_OPEN=t2 HANABI_TEST_SEARCH=ledger

# Transcript preview evidence: work rows on the shader and flat, plus the
# drilled model menu and one family submenu.
WORK_DARK='{"window_width":1100,"window_height":760,"open_tabs":["rwork"],"active_tab":"rwork","theme":"dark","disclosure_chips_open":true}'
WORK_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["rwork"],"active_tab":"rwork","theme":"light","disclosure_chips_open":true}'
capture 143_transcript_work_rows_dark "$WORK_DARK" HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rwork
capture 144_transcript_work_rows_light "$WORK_LIGHT" HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rwork
capture 145_composer_model_menu_dark "$TABS_DARK" HANABI_TEST_OVERLAY=model
capture 146_composer_model_menu_light "$TABS_LIGHT" HANABI_TEST_OVERLAY=model
capture 147_composer_model_submenu_dark "$TABS_DARK" HANABI_TEST_OVERLAY=model:Claude
capture 148_composer_model_submenu_light "$TABS_LIGHT" HANABI_TEST_OVERLAY=model:Claude
WORK_FLAT_DARK='{"window_width":1100,"window_height":760,"open_tabs":["rwork"],"active_tab":"rwork","theme":"dark","disclosure_chips_open":true,"background":"off"}'
WORK_FLAT_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["rwork"],"active_tab":"rwork","theme":"light","disclosure_chips_open":true,"background":"off"}'
capture 149_transcript_work_flat_dark "$WORK_FLAT_DARK" HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rwork
capture 150_transcript_work_flat_light "$WORK_FLAT_LIGHT" HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rwork

# Companion and artifacts: a report an agent just wrote, the kinds around
# it, and the exit card for a file this app doesn't draw. Each scene opens
# its artifact through the click's own path, fetch included.
ART_DARK='{"window_width":1100,"window_height":760,"open_tabs":["t1"],"active_tab":"t1","theme":"dark"}'
ART_LIGHT='{"window_width":1100,"window_height":760,"open_tabs":["t1"],"active_tab":"t1","theme":"light"}'
capture 151_artifact_report_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=report HANABI_ARTIFACT_OPEN=report.md HANABI_OPEN=t1
capture 152_artifact_report_light "$ART_LIGHT" HANABI_ARTIFACT_DEMO=report HANABI_ARTIFACT_OPEN=report.md HANABI_OPEN=t1
capture 153_artifact_code_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=report HANABI_ARTIFACT_OPEN=reconcile.py HANABI_OPEN=t1
capture 154_artifact_json_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=data HANABI_ARTIFACT_OPEN=rows.json HANABI_OPEN=t1
capture 155_artifact_notebook_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=data HANABI_ARTIFACT_OPEN=analysis.ipynb HANABI_OPEN=t1
capture 156_artifact_decision_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=data HANABI_ARTIFACT_OPEN=decision.json HANABI_OPEN=t1
capture 157_artifact_exits_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=exits HANABI_ARTIFACT_OPEN=shadow.db HANABI_OPEN=t1 HANABI_WEB_BASE_URL=https://web.example.test/chat
capture 158_artifact_big_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=big HANABI_ARTIFACT_OPEN=big-report.md HANABI_OPEN=t1 HANABI_WEB_BASE_URL=https://web.example.test/chat

capture 159_companion_task_split_dark "$ART_DARK" HANABI_OPEN=t1 HANABI_TEST_OVERLAY=companion-task
capture 160_companion_diff_split_dark "$ART_DARK" HANABI_OPEN=t1 HANABI_TEST_OVERLAY=companion
capture_sized 161_companion_report_docked_dark "1440 x 900" '{"window_width":1440,"window_height":900,"open_tabs":["t1"],"active_tab":"t1","theme":"dark"}' HANABI_WIN_W=1440 HANABI_WIN_H=900 HANABI_ARTIFACT_DEMO=report HANABI_ARTIFACT_OPEN=report.md HANABI_COMPANION_POSTURE=split HANABI_OPEN=t1
capture 162_companion_stage_dark "$ART_DARK" HANABI_OPEN=t1 HANABI_TEST_OVERLAY=companion-stage
capture 163_companion_tabs_dark "$ART_DARK" HANABI_OPEN=t1 HANABI_TEST_OVERLAY=companion-tabs
capture 164_companion_roster_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=report HANABI_OPEN=t1 HANABI_TEST_OVERLAY=companion-roster
capture_sized 165_companion_task_light "1440 x 900" '{"window_width":1440,"window_height":900,"open_tabs":["t1"],"active_tab":"t1","theme":"light"}' HANABI_WIN_W=1440 HANABI_WIN_H=900 HANABI_OPEN=t1 HANABI_TEST_OVERLAY=companion-task
capture_sized 166_companion_task_split_1440_dark "1440 x 900" '{"window_width":1440,"window_height":900,"open_tabs":["t1"],"active_tab":"t1","theme":"dark"}' HANABI_WIN_W=1440 HANABI_WIN_H=900 HANABI_OPEN=t1 HANABI_TEST_OVERLAY=companion-task

# The message fixture (api/message_fixture.h) at a 720pt pane, tall enough
# for the whole transcript: flat ground for shape, the backdrop for the
# metadata halo, and runs uncompressed so the collapsed thinking and tool
# rows are in frame. A 1024 window leaves the pane 720 wide (the 280 sidebar
# and three 8pt insets take the rest), and 2417 leaves it 2250 tall below
# the drag band, the tab strip and the composer -- the size the reference
# filmed the same content at, so the two can be laid side by side.
#
# These six ask for the machine's faces, and ordinary states don't. A
# headless run otherwise ignores installed fonts so baselines stay
# deterministic, and the bundled faces are Regular only: without the flag
# every heading and bold lead flattens to one weight and the body runs
# about seven percent narrow, because it isn't the platform face a reader
# actually gets. A comparison that starts there is comparing the capture
# harness, not the app.
MSG_FLAT_DARK='{"window_width":1024,"window_height":2417,"open_tabs":["rmessages"],"active_tab":"rmessages","theme":"dark","background":"off","visual_migration":1,"fold_long_messages":false}'
MSG_FLAT_LIGHT='{"window_width":1024,"window_height":2417,"open_tabs":["rmessages"],"active_tab":"rmessages","theme":"light","background":"off","visual_migration":1,"fold_long_messages":false}'
MSG_DARK='{"window_width":1024,"window_height":2417,"open_tabs":["rmessages"],"active_tab":"rmessages","theme":"dark","visual_migration":1,"fold_long_messages":false}'
MSG_LIGHT='{"window_width":1024,"window_height":2417,"open_tabs":["rmessages"],"active_tab":"rmessages","theme":"light","visual_migration":1,"fold_long_messages":false}'
MSG_WORK_DARK='{"window_width":1024,"window_height":2417,"open_tabs":["rmessages"],"active_tab":"rmessages","theme":"dark","background":"off","visual_migration":1,"fold_long_messages":false}'
MSG_WORK_LIGHT='{"window_width":1024,"window_height":2417,"open_tabs":["rmessages"],"active_tab":"rmessages","theme":"light","background":"off","visual_migration":1,"fold_long_messages":false}'
capture_sized 167_messages_flat_dark "1024 x 2417" "$MSG_FLAT_DARK" HANABI_WIN_W=1024 HANABI_WIN_H=2417 HANABI_MESSAGE_FIXTURE_DEMO=1 HANABI_OPEN=rmessages HANABI_ALLOW_SYSTEM_FONTS_HEADLESS=1
capture_sized 168_messages_flat_light "1024 x 2417" "$MSG_FLAT_LIGHT" HANABI_WIN_W=1024 HANABI_WIN_H=2417 HANABI_MESSAGE_FIXTURE_DEMO=1 HANABI_OPEN=rmessages HANABI_ALLOW_SYSTEM_FONTS_HEADLESS=1
capture_sized 169_messages_backdrop_dark "1024 x 2417" "$MSG_DARK" HANABI_WIN_W=1024 HANABI_WIN_H=2417 HANABI_MESSAGE_FIXTURE_DEMO=1 HANABI_OPEN=rmessages HANABI_ALLOW_SYSTEM_FONTS_HEADLESS=1
capture_sized 170_messages_backdrop_light "1024 x 2417" "$MSG_LIGHT" HANABI_WIN_W=1024 HANABI_WIN_H=2417 HANABI_MESSAGE_FIXTURE_DEMO=1 HANABI_OPEN=rmessages HANABI_ALLOW_SYSTEM_FONTS_HEADLESS=1
capture_sized 171_messages_work_dark "1024 x 2417" "$MSG_WORK_DARK" HANABI_WIN_W=1024 HANABI_WIN_H=2417 HANABI_EXPAND=1 HANABI_MESSAGE_FIXTURE_DEMO=1 HANABI_OPEN=rmessages HANABI_ALLOW_SYSTEM_FONTS_HEADLESS=1
capture_sized 172_messages_work_light "1024 x 2417" "$MSG_WORK_LIGHT" HANABI_WIN_W=1024 HANABI_WIN_H=2417 HANABI_EXPAND=1 HANABI_MESSAGE_FIXTURE_DEMO=1 HANABI_OPEN=rmessages HANABI_ALLOW_SYSTEM_FONTS_HEADLESS=1

# Marks carry shapes: element badges and icons, and a durable screenshot
# that shows itself in the bubble beside a PDF that wears its page.
capture 173_element_marks_dark "$NOTABS_DARK" HANABI_ELEMENTS_TREE=icons HANABI_OPEN=relementtree
capture 174_durable_attachments_dark "$NOTABS_DARK" HANABI_TOKEN_FIXTURE_DEMO=1 HANABI_OPEN=rattach

# The Artifacts library over an open conversation's spread, both themes.
capture 175_artifacts_library_dark "$ART_DARK" HANABI_ARTIFACT_DEMO=library HANABI_OPEN=t1 HANABI_VIEW=artifacts
capture 176_artifacts_library_light "$ART_LIGHT" HANABI_ARTIFACT_DEMO=library HANABI_OPEN=t1 HANABI_VIEW=artifacts

capture 177_welcome_tour_dark '{"window_width":1100,"window_height":760,"open_tabs":["hanabi:surface/welcome"],"active_tab":"hanabi:surface/welcome","theme":"dark"}'
capture 178_welcome_tour_light '{"window_width":1100,"window_height":760,"open_tabs":["hanabi:surface/welcome"],"active_tab":"hanabi:surface/welcome","theme":"light"}'

listing && exit 0

echo
echo "=== SUMMARY ==="
if [ "${#SUMMARY[@]}" -eq 0 ]; then
    echo "no states matched HANABI_SCREENS_FILTER='$FILTER'" >&2
    exit 1
fi
for line in "${SUMMARY[@]}"; do echo "$line"; done

if [ "$FAILED" -ne 0 ]; then
    echo
    echo "RESULT: FAILED -- one or more captures missing or not ${EXPECT_DIM// /}." >&2
    exit 1
fi
echo
echo "RESULT: OK -- all captures present at their declared dimensions."
exit 0
