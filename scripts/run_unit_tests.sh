#!/usr/bin/env bash
# Run each test executable given on the command line, from the repo root,
# and print the one summary line the makefile's RUN_TESTS macro printed.
# The runner is scripts/run_unit_tests.py; it says why the executables
# overlap and why test_perf doesn't. Called by `zig build unit`.
set -u
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ "$(uname -s)" = "Darwin" ]; then PYTHON3=/usr/bin/python3; else PYTHON3="$(command -v python3 || true)"; fi
exec "$PYTHON3" -I "$SCRIPT_DIR/run_unit_tests.py" "$@"
