#!/usr/bin/env bash
# ===========================================================================
# scripts/composer_chrome_gate.sh -- the composer's INTERIOR and its FOCUS
# EDGE, in pixels.
#
# Two properties of the reply field that every other gate is blind to, and
# that no scripted-UI assertion can reach: `assert_ui` reads x/y/w/h/text and
# nothing about colour, and the screenshot baselines under
# docs/screenshots/baselines are stale enough that 28 of 30 screens differ at
# ~100% -- so "the composer still looks right" has been an opinion.
#
#   1. THE INTERIOR IS THE WINDOW COLOUR. The reference app's input is an outline on the
#      window plane, not a filled pill: the 1px border is the only thing that
#      says where the field is (main_pane_system.h, composer_input_wrap). A
#      widget that paints its own Theme::Usage::Secondary fill over the field
#      rect breaks that, and it breaks it silently -- the layout does not move
#      and every geometric assertion still passes.
#
#   2. (Since f14f1bc: a focused field keeps its hairline and draws NO accent
#      edge -- arm 3 below. What follows is the original rule.) One accent row on the top of the
#      field and one on the bottom, and neither of them when it is not
#      focused. This is the field's OWN focused border, which is not the
#      app's :focus-visible ring (src/ui/focus_visible.h) and is not gated on
#      arming -- the caret and this edge are what say "typing goes here", and
#      the ring is what says "the keyboard walked here".
#
# Both are captured at 1100x760 with the standard three-tab dark fixture, the
# same one scripts/screens.sh uses, in an isolated HOME with the mock backend.
# The field is LOCATED rather than hardcoded: the wrap's own 1px border rows
# are found by scanning a column upward from the window floor, so a composer
# that moves vertically still gets measured instead of silently passing.
# ===========================================================================
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EXE="$ROOT/output/hanabi.exe"

if [ ! -x "$EXE" ]; then
    echo "ERROR: $EXE not found. Build it with 'zig build'." >&2
    exit 2
fi

OUTDIR="$(mktemp -d /tmp/hanabi_chrome_gate.XXXXXX)"
trap 'rm -rf "$OUTDIR" /tmp/hanabi_chrome_home.*; pkill -9 -f "^$EXE" >/dev/null 2>&1' EXIT

# A FRESH HOME per capture, not one shared by both. The app persists settings
# on exit, so a second run out of the same HOME reads back what the first one
# wrote -- which moved the transcript and made the two frames differ hundreds
# of rows above the composer, in a gate whose whole claim is that focus
# repaints nothing else.
shoot() {  # shoot <out.png> [extra env assignments...]
    local out="$1"; shift
    local h
    h="$(mktemp -d /tmp/hanabi_chrome_home.XXXXXX)"
    mkdir -p "$h/Library/Application Support/hanabi"
    cat > "$h/Library/Application Support/hanabi/settings.json" <<'JSON'
{"window_width":1100,"window_height":760,"open_tabs":["t2","t6","t1"],"active_tab":"t2","theme":"dark"}
JSON
    rm -f "$out"
    env HOME="$h" HANABI_WIN_W=1100 HANABI_WIN_H=760 HANABI_BACKEND=mock \
        HANABI_CONFIG="/tmp/none_chrome_$$" "$@" \
        "$EXE" --screenshot "$out" > "$OUTDIR/shot.log" 2>&1 &
    local pid=$!
    local i
    for i in $(seq 1 2000); do kill -0 "$pid" 2>/dev/null || break; sleep 0.02; done
    kill -9 "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    pkill -9 -f "^$EXE" >/dev/null 2>&1
    [ -s "$out" ] || { echo "FAIL: no capture at $out" >&2
                       tail -20 "$OUTDIR/shot.log" >&2; return 1; }
    return 0
}

shoot "$OUTDIR/rest.png"  env                              || exit 1
shoot "$OUTDIR/focus.png" env HANABI_TEST_FOCUS_COMPOSER=1 || exit 1

python3 - "$OUTDIR/rest.png" "$OUTDIR/focus.png" <<'PY'
import sys
from PIL import Image

rest_p, focus_p = sys.argv[1], sys.argv[2]

# The dock the composer became. It used to be an outlined box on the window
# plane, and this gate looked for that box's two hairline rows; the field is
# flush now, a band of the field role with one hairline between it and the
# toolbar under it. Nobody updated the gate, so it reported a broken capture
# about a composer that was right there.
#
#   field    roles().field, lightened 2% toward the stripe while focused
#            (main_pane_composer_unit.cpp) -- the whole focus signal apart
#            from the caret, which is why the band below has to be exact
#   hairline the one rule between the field and the toolbar
#   accent   the pane ring's blue, which must not appear inside the field
FIELD = (19, 28, 38)
FIELD_FOCUSED = (21, 31, 42)
HAIRLINE = (54, 66, 78)
ACCENT = (105, 184, 230)

COLS = (600, 700, 800, 900, 1000)
PROBE = 600
failures = []


def load(path):
    im = Image.open(path).convert("RGB")
    return im, im.load(), im.size


rest, rpx, (W, H) = load(rest_p)
focus, fpx, _ = load(focus_p)

# The hairline, found rather than hardcoded: the one row of that colour in
# the bottom of the window at the probe column. The field is the run of field
# colour directly above it.
rules = [y for y in range(H - 140, H) if rpx[PROBE, y] == HAIRLINE]
if len(rules) != 1:
    print("FAIL  found %d composer hairline rows at x=%d, expected 1: %s"
          % (len(rules), PROBE, rules))
    print("      (nothing below is measurable; this is a broken capture or a")
    print("       composer that no longer draws its rule)")
    sys.exit(1)
bot = rules[0]
top = bot - 1
while top > 0 and rpx[PROBE, top - 1] == FIELD:
    top -= 1
print("composer field  y=%d..%d, hairline y=%d" % (top, bot - 1, bot))
if bot - top < 20:
    failures.append("the field band is %d rows, too short to be the composer"
                    % (bot - top))


def interior(px, want, label):
    wrong = {}
    for y in range(top, bot):
        for x in COLS:
            if px[x, y] != want:
                wrong[px[x, y]] = wrong.get(px[x, y], 0) + 1
    total = (bot - top) * len(COLS)
    if wrong:
        worst = sorted(wrong.items(), key=lambda kv: -kv[1])[:3]
        failures.append(
            "interior fill (%s): %d/%d sampled pixels are not %s -- %s"
            % (label, sum(wrong.values()), total, want,
               ", ".join("%s x%d" % (c, n) for c, n in worst)))
    else:
        print("OK    interior (%s): %d sampled pixels, all %s" % (label, total, want))


# --- 1 and 3. the field's own colour, resting and focused -----------------
# A widget painting its own Secondary fill over the field shows up here as a
# solid block of one wrong colour, and so does a focus edge that came back.
interior(rpx, FIELD, "rest")
interior(fpx, FIELD_FOCUSED, "focus")

# --- 2. the hairline survives, whole ---------------------------------------
# The field sits flush against this rule, so an opaque fill one row too tall
# eats it. It has to run the pane's width in both states.
for px, label in ((rpx, "rest"), (fpx, "focus")):
    cols = [x for x in range(W) if px[x, bot] == HAIRLINE]
    if len(cols) < 700:
        failures.append(
            "the composer hairline (%s) covers %d columns at y=%d, wants the "
            "pane's width -- something is painting over the rule"
            % (label, len(cols), bot))
    else:
        print("OK    hairline (%s): %d columns, x=%d..%d"
              % (label, len(cols), min(cols), max(cols)))

# No accent inside the field in either state: the pane ring below the toolbar
# is the only blue this band gets.
for px, label in ((rpx, "rest"), (fpx, "focus")):
    rows = [y for y in range(top, bot) if any(px[x, y] == ACCENT for x in COLS)]
    if rows:
        failures.append("accent rows inside the %s composer at y=%s" % (label, rows))
    else:
        print("OK    %s: no accent inside the field" % label)

# --- 4. focus changes NOTHING above the composer ---------------------------
# The transcript must be byte-identical: a focus state that repaints it will
# show up in every screenshot comparison the app has. Below the field the
# toolbar lightens with the dock, so the band runs to the pane ring.
from PIL import ImageChops
d = ImageChops.difference(rest, focus).getbbox()
if d is not None and d[1] < top:
    failures.append(
        "focusing the composer changed pixels above it: diff bbox %s, "
        "composer starts y=%d" % (d, top))
else:
    print("OK    focus repaints nothing above the composer (bbox %s)" % (d,))

print()
if failures:
    print("FAIL  composer chrome gate")
    for f in failures:
        print("  - " + f)
    sys.exit(1)
print("PASS  composer chrome gate")
PY
rc=$?
exit $rc
