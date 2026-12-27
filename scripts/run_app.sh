#!/usr/bin/env bash
# `zig build run`: the makefile's `run` recipe. The binary is already built and
# installed by the step this script depends on: the optimised app in output/,
# because this is how a person uses Hanabi all day and the unoptimised frame
# isn't one anybody should have to live in. HANABI_EXE points somewhere else
# on purpose, which is all `run-dev` does.
#
# Butterfly comes up first, or the one already running is reused, and the
# app learns its services from there. That doesn't change what this
# command opens: the same .settings.json goes to Butterfly by name, a
# launch with nothing configured still lands on the environment or the
# mock, and a Butterfly that won't start leaves the launch exactly as it
# was before it existed. What changes is that Settings can now connect a
# service, including on the fresh clone that has none.
set -u
ORIGINAL_CWD="$PWD"
cd "$(dirname "$0")/.."

# The address goes in the environment when there is one. The helper says
# why on stderr when there isn't, and it never spawns a local Butterfly
# over an address somebody named.
export_butterfly() {
    local url=""
    if [ -n "${1:-}" ]; then
        url="$(/usr/bin/python3 scripts/butterfly_launch.py --settings "$1")" || url=""
    else
        url="$(/usr/bin/python3 scripts/butterfly_launch.py)" || url=""
    fi
    if [ -n "$url" ]; then
        export HANABI_BUTTERFLY_URL="$url"
    else
        echo "==> butterfly: running without it, the way this launch ran before." >&2
    fi
}

# A local endpoint file outranks .env and the old defaults, and the app
# shows its error in Settings when the file is malformed rather than
# quietly running sample data. Butterfly reads that same file, and the
# path stays exported so a layout named relative to it still resolves.
SETTINGS_FILE="$(/usr/bin/python3 scripts/backend_settings.py --find "$ORIGINAL_CWD")"
if [ -n "$SETTINGS_FILE" ]; then
    export HANABI_SETTINGS_JSON="$SETTINGS_FILE"
    export_butterfly "$SETTINGS_FILE"
    echo "==> backend: .settings.json (Settings > Backend switches it)"
    exec "${HANABI_EXE:-./output/hanabi.exe}" "$@"
fi
set -a; [ -f .env ] && . ./.env; set +a
export HANABI_BACKEND="${HANABI_BACKEND:-journal}"
# After .env, so an address written there is the named one. A Butterfly
# holding only chat services, or none yet, doesn't replace the backend
# below; its services stand beside it.
export_butterfly ""
if [ "$HANABI_BACKEND" = "journal" ] && [ -z "${HANABI_JOURNAL_HOST:-}" ]; then
    echo "==> HANABI_BACKEND=journal, but HANABI_JOURNAL_HOST is unset."
    echo "    Running the OFFLINE MOCK unless Butterfly holds a journal"
    echo "    service of its own. Write .settings.json (see"
    echo "    .settings.example.json), or set the HANABI_JOURNAL_* values in .env."
else
    echo "==> backend: $HANABI_BACKEND"
fi
exec "${HANABI_EXE:-./output/hanabi.exe}" "$@"
