#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EXE="$ROOT/output/hanabi_uitest.exe"
HOME_DIR="$(mktemp -d /tmp/hanabi_tab_persist.XXXXXX)"
trap 'rm -rf "$HOME_DIR"' EXIT

SETTINGS_DIR="$HOME_DIR/Library/Application Support/hanabi"
SETTINGS="$SETTINGS_DIR/settings.json"
CACHE="$HOME_DIR/cache"
PREPARE="$ROOT/tests/harness/tab_persistence_prepare.e2e"
RELAUNCH="$ROOT/tests/harness/tab_persistence_relaunch.e2e"
mkdir -p "$SETTINGS_DIR" "$CACHE"
sed -nE 's/^# settings:[[:space:]]*//p' "$PREPARE" | head -1 > "$SETTINGS"

COMMON=(HOME="$HOME_DIR" HANABI_CONFIG="$HOME_DIR/no-such-config.json"
        HANABI_CACHE_DIR="$CACHE" HANABI_TOKEN_FILE="$HOME_DIR/token.json"
        HANABI_BACKEND=mock HANABI_MOCK_NOW=1781524800 TZ=UTC)

env "${COMMON[@]}" "$EXE" --e2e "$PREPARE"

python3 - "$SETTINGS" "$SETTINGS_DIR/layout-document.json" <<'PY'
import json
import sys

with open(sys.argv[1]) as f:
    settings = json.load(f)
with open(sys.argv[2]) as f:
    document = json.load(f)
# The document owns the layout, so the flat record is gone rather than kept
# in step with it.
assert settings["open_tabs"] == [], settings["open_tabs"]
assert "tab_layout" not in settings, settings.get("tab_layout")
root = document["windows"][0]["root"]
assert root["kind"] == "split" and root["axis"] == "row", root
assert [c["item"] for c in root["children"][0]["children"]] == ["t1", "t4"], root
assert document["items"]["t1"]["pinned"] is True, document["items"]
assert len(document["closed"]) == 1, document["closed"]
assert document["closed"][0]["node"]["item"] == "t3", document["closed"]
assert document["closed"][0]["origin"]["splitAxis"] == "column", document["closed"]
PY

env "${COMMON[@]}" "$EXE" --e2e "$RELAUNCH"

AMBIG_HOME="$HOME_DIR/ambiguous"
AMBIG_SETTINGS="$AMBIG_HOME/Library/Application Support/hanabi/settings.json"
AMBIG_SCRIPT="$ROOT/tests/harness/tab_persistence_same_thread.e2e"
mkdir -p "$(dirname "$AMBIG_SETTINGS")" "$AMBIG_HOME/cache"
sed -nE 's/^# settings:[[:space:]]*//p' "$AMBIG_SCRIPT" | head -1 > "$AMBIG_SETTINGS"
AMBIG_COMMON=(HOME="$AMBIG_HOME" HANABI_CONFIG="$AMBIG_HOME/no-such-config.json"
              HANABI_CACHE_DIR="$AMBIG_HOME/cache"
              HANABI_TOKEN_FILE="$AMBIG_HOME/token.json" HANABI_BACKEND=mock
              HANABI_MOCK_NOW=1781524800 TZ=UTC)
env "${AMBIG_COMMON[@]}" "$EXE" --e2e "$AMBIG_SCRIPT"
python3 - "$(dirname "$AMBIG_SETTINGS")/layout-document.json" <<'PY'
import json
import sys

with open(sys.argv[1]) as f:
    document = json.load(f)
root = document["windows"][0]["root"]
assert root["kind"] == "tabs", root
assert [c["item"] for c in root["children"]] == ["t2"], root
PY
env "${AMBIG_COMMON[@]}" "$EXE" --e2e "$AMBIG_SCRIPT"

echo "tab persistence relaunch: PASS"
