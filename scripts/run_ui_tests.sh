#!/usr/bin/env bash
# ===========================================================================
# scripts/run_ui_tests.sh  --  run every scripted UI test (tests/ui/*.e2e)
#
# The runner itself is scripts/run_ui_tests.py, which explains the
# isolation, the launch policy and why headless scripts overlap while
# windowed ones don't. This file stays because it's the name the build,
# the gates and everyone's fingers use, and because it pins the
# interpreter: the supervisor targets the Mac's own python3, not
# whichever one a caller's PATH happens to carry.
# ===========================================================================
set -u
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ "$(uname -s)" = "Darwin" ]; then PYTHON3=/usr/bin/python3; else PYTHON3="$(command -v python3 || true)"; fi
[ -n "$PYTHON3" ] && [ -x "$PYTHON3" ] || { echo "error: python3 not found (the runner needs it)" >&2; exit 65; }
exec "$PYTHON3" -I "$SCRIPT_DIR/run_ui_tests.py" "$@"
