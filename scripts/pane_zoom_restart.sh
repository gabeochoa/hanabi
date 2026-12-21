#!/bin/bash
# Two-process proof that pane zoom survives a RESTART: process 1 pinches into
# a Multiplex cell and quits standing there; process 2 is a plain production
# startup on the SAME private HOME -- the layout document and the settings
# file process 1 wrote, with no imported layout named -- and must reopen
# inside that cell. Reloading settings inside one process proves only the
# bytes; this proves the startup path, including the trim that reads the path
# against the document it was restored with. Mock backend; nothing outside $ISO.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
EXE="$ROOT/output/hanabi_uitest.exe"
[ -x "$EXE" ] || { echo "no $EXE -- zig build uitest-build"; exit 2; }
ISO="$(mktemp -d /tmp/hanabi_zoom_restart.XXXXXX)"
trap '[ "${KEEP_ISO:-0}" = 1 ] && echo "kept $ISO for diagnosis" || rm -rf "$ISO"' EXIT
fail() { KEEP_ISO=1; grep -E 'E2E ERROR|TIMEOUT\]' "/tmp/hanabi_zoom_restart_$1.log" | head -3; exit 1; }
SUP="$ISO/Library/Application Support/hanabi"; mkdir -p "$SUP" "$ISO/cache"
FIRST="$ROOT/tests/restart/pane_zoom_first.e2e"
sed -nE 's/^# settings:[[:space:]]*//p' "$FIRST" | head -1 > "$SUP/settings.json"
common() {
  env HOME="$ISO" HANABI_CONFIG="$ISO/no-such-config.json" HANABI_CACHE_DIR="$ISO/cache" \
      TZ=UTC HANABI_MOCK_NOW=1781524800 HANABI_TOKEN_FILE="$ISO/token.json" HANABI_BACKEND=mock "$@"
}
# Only the first process imports a layout. The second one gets whatever the
# first saved, which is the whole point.
common HANABI_SETTINGS_JSON="$ROOT/tests/fixtures/layout/drag.settings.json" \
  "$EXE" --e2e "$FIRST" > /tmp/hanabi_zoom_restart_first.log 2>&1
rc=$?; echo "first rc=$rc"; [ $rc -eq 0 ] || fail first
PATH_SAVED=$(python3 -c "import json,sys; print(repr(json.load(open(sys.argv[1])).get('pane_zoom_path','')))" "$SUP/settings.json")
[ "$PATH_SAVED" != "''" ] || { echo "process 1 left no pane_zoom_path in settings.json"; KEEP_ISO=1; exit 1; }
[ -f "$SUP/layout-document.json" ] || { echo "process 1 saved no layout document"; KEEP_ISO=1; exit 1; }
echo "settings.json after process 1: pane_zoom_path=$PATH_SAVED"
common "$EXE" --e2e "$ROOT/tests/restart/pane_zoom_second.e2e" \
  > /tmp/hanabi_zoom_restart_second.log 2>&1
rc=$?; echo "second rc=$rc"; [ $rc -eq 0 ] || fail second
grep -E '^\[pinch\] expect' /tmp/hanabi_zoom_restart_second.log || true
echo "pane zoom survived a restart: same cell, same strip, Escape still steps out"
