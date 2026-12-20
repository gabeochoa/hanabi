#!/usr/bin/env bash
# The makefile's `source-checks` recipe, in scripts/source_checks.py.
#   --branding-dir <dir>   the generated branding directory (build.zig hands it
#                          over; the branding checker compares against it)
set -u
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec /usr/bin/python3 -I "$SCRIPT_DIR/source_checks.py" "$@"
