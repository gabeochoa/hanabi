#!/usr/bin/env bash
# Capture one named app's window as a 1x PNG.
#
# A real AppKit app on a retina screen has a 2x window buffer, while
# Hanabi's headless capture is 1x. This downsamples the other app rather
# than upscaling Hanabi, because upscaling invents pixels and flatters
# the comparison. The window is captured by id, not by screen region, so
# whatever else is on the desktop can't land in the reference.
#
#   usage: shoot_window.sh <app-name> <out.png>
set -u
APP="${1:?usage: shoot_window.sh <app-name> <out.png>}"
OUT="${2:?usage: shoot_window.sh <app-name> <out.png>}"
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

read -r WIN X Y W H REST < <("$DIR/winlist" "$APP" | head -1)
if [ -z "${WIN:-}" ]; then
    echo "shoot_window: no $APP window on screen" >&2
    exit 2
fi

TMP="$(mktemp /tmp/window_shot.XXXX).png"
screencapture -x -o -l"$WIN" "$TMP" || exit 2
sips -z "$H" "$W" "$TMP" --out "$OUT" >/dev/null || exit 2
rm -f "$TMP"
echo "$OUT  (${W}x${H} logical, from window $WIN)"
