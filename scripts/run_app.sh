#!/usr/bin/env bash
# `zig build run`: the makefile's `run` recipe. The binary is already built and
# installed by the step this script depends on: the optimised app in output/,
# because this is how a person uses Hanabi all day and the unoptimised frame
# isn't one anybody should have to live in. HANABI_EXE points somewhere else
# on purpose, which is all `run-dev` does.
set -u
ORIGINAL_CWD="$PWD"
cd "$(dirname "$0")/.."
# A local endpoint file outranks .env and the old defaults, and the app
# shows its error in Settings when the file is malformed rather than
# quietly running sample data.
SETTINGS_FILE="$(/usr/bin/python3 scripts/backend_settings.py --find "$ORIGINAL_CWD")"
if [ -n "$SETTINGS_FILE" ]; then
    export HANABI_SETTINGS_JSON="$SETTINGS_FILE"
    echo "==> backend: .settings.json (Settings > Backend switches it)"
    exec "${HANABI_EXE:-./output/hanabi.exe}" "$@"
fi
set -a; [ -f .env ] && . ./.env; set +a
export HANABI_BACKEND="${HANABI_BACKEND:-journal}"
if [ "$HANABI_BACKEND" = "journal" ] && [ -z "${HANABI_JOURNAL_HOST:-}" ]; then
    echo "==> HANABI_BACKEND=journal, but HANABI_JOURNAL_HOST is unset."
    echo "    Running the OFFLINE MOCK. Write .settings.json (see"
    echo "    .settings.example.json), or set the HANABI_JOURNAL_* values in .env."
else
    echo "==> backend: $HANABI_BACKEND"
fi
exec "${HANABI_EXE:-./output/hanabi.exe}" "$@"
