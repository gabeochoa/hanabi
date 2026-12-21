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

# The two ways tabs were lost in December, as real launches. A store that
# a unit test guards is only half the evidence: the empty document came
# from startup, and the settings change that followed it came through the
# ordinary UI, so both belong in a process.
FAILED_HOME="$HOME_DIR/failed-launch"
EMPTY_HOME="$HOME_DIR/empty-store"
python3 - "$ROOT" "$FAILED_HOME" "$EMPTY_HOME" <<'PY'
import json
import os
import shutil
import sys
from pathlib import Path

root, failed, empty = (Path(a) for a in sys.argv[1:])

def document(tabs, endpoint=""):
    items = {t: {"kind": "session"} for t in tabs}
    strips = [
        {"kind": "tabs", "id": f"tabs-{i + 1}", "selected": f"panel-{i + 1}",
         "children": [{"kind": "panel", "id": f"panel-{i + 1}", "item": t}]}
        for i, t in enumerate(tabs)
    ]
    root_node = ({"kind": "split", "id": "split-1", "axis": "row",
                  "sizes": [0.5, 0.5], "children": strips}
                 if len(strips) > 1 else {"kind": "tabs", "id": "tabs-1", "children": []})
    doc = {"version": 1, "activeWindow": "window-1", "nextId": 100,
           "sidebar": {"collapsed": False, "width": 280},
           "settings": {"maxDepth": 36, "minFraction": 0.1, "duplicates": False},
           "items": items, "closed": [],
           "windows": [{"id": "window-1", "root": root_node,
                        "info": {"showsSidebar": True,
                                 **({"focused": "panel-2"} if tabs else {})}}]}
    if endpoint:
        doc["backend_endpoint"] = endpoint
    return doc

def seed(home, doc):
    support = home / "Library/Application Support/hanabi"
    support.mkdir(parents=True)
    (home / "cache").mkdir()
    (support / "settings.json").write_text(json.dumps({
        "window_width": 1100, "window_height": 760, "open_tabs": [],
        "active_tab": "", "theme": "dark", "show_timestamps": True}))
    (support / "layout-document.json").write_text(json.dumps(doc))
    return support

# Tabs saved for "live", launched below against the dummy endpoint a
# settings edit left behind.
seed(failed, document(["t1", "t2"], endpoint="live"))

# An own store that exists and says nothing, a configured layout file
# with an old modification time, and a stray key beside the line naming it.
seed(empty, document([]))
source = empty / "elsewhere-layout.json"
shutil.copyfile(root / "tests/fixtures/layout/collapsed-layout.json", source)
os.utime(source, (1_000_000_000, 1_000_000_000))
(empty / ".settings.json").write_text(json.dumps({
    "default_endpoint": "mock",
    "layout_file": "elsewhere-layout.json",
    "wire_names": {},
    "endpoints": [{"id": "local", "name": "Local", "type": "http",
                   "base_url": "http://127.0.0.1:8787"}]}))
PY

env HOME="$FAILED_HOME" HANABI_CONFIG="$FAILED_HOME/no-such-config.json" \
    HANABI_CACHE_DIR="$FAILED_HOME/cache" \
    HANABI_TOKEN_FILE="$FAILED_HOME/token.json" \
    HANABI_SETTINGS_JSON="$ROOT/tests/fixtures/backend/dummy.settings.json" \
    HANABI_BACKEND=journal HANABI_MOCK_NOW=1781524800 TZ=UTC \
    "$EXE" --e2e "$ROOT/tests/harness/tab_persistence_failed_launch.e2e"
python3 - "$FAILED_HOME" <<'PY'
import json
import sys
from pathlib import Path

support = Path(sys.argv[1]) / "Library/Application Support/hanabi"
settings = json.loads((support / "settings.json").read_text())
# The settings change really landed; this isn't a launch that kept the
# tabs by failing to save anything at all.
assert settings["show_timestamps"] is False, settings.get("show_timestamps")
for name in ("layout-document.json", "layout-document.json.bak"):
    document = json.loads((support / name).read_text())
    assert {"t1", "t2"} <= set(document["items"]), (name, document["items"])
    assert document["backend_endpoint"] == "live", (name, document.get("backend_endpoint"))
PY

# The source's bytes before the launch, so read-only is checked rather
# than assumed from the importer opening it for input.
EMPTY_SOURCE_SUM="$(shasum -a 256 "$EMPTY_HOME/elsewhere-layout.json" | awk '{print $1}')"
env HOME="$EMPTY_HOME" HANABI_CONFIG="$EMPTY_HOME/no-such-config.json" \
    HANABI_CACHE_DIR="$EMPTY_HOME/cache" \
    HANABI_TOKEN_FILE="$EMPTY_HOME/token.json" \
    HANABI_SETTINGS_JSON="$EMPTY_HOME/.settings.json" \
    HANABI_MOCK_NOW=1781524800 TZ=UTC \
    "$EXE" --e2e "$ROOT/tests/harness/tab_persistence_empty_store.e2e"
python3 - "$EMPTY_HOME" "$EMPTY_SOURCE_SUM" <<'PY'
import hashlib
import json
import sys
from pathlib import Path

home = Path(sys.argv[1])
support = home / "Library/Application Support/hanabi"
for name in ("layout-document.json", "layout-document.json.bak"):
    document = json.loads((support / name).read_text())
    assert {"t1", "t2"} <= set(document["items"]), (name, document["items"])
source = home / "elsewhere-layout.json"
assert hashlib.sha256(source.read_bytes()).hexdigest() == sys.argv[2]
assert int(source.stat().st_mtime) == 1_000_000_000, source.stat().st_mtime
assert not Path(str(source) + ".bak").exists()
assert not Path(str(source) + ".tmp").exists()
PY

echo "tab persistence relaunch: PASS"
