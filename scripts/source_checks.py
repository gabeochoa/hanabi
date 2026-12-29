#!/usr/bin/env python3
"""Every source checker, run at once and reported in order.

The checkers read the tree and their own scratch directories; none of
them reads what another wrote, so running them in sequence only made
the machine wait. Every checker still runs and the exit code is still
the OR of theirs, because one red shouldn't hide the next. Output
prints in the order the old script ran them, so a failure reads the
same way it always did.
"""

import concurrent.futures
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CHECKS = [
    "scripts/check_label_padding.py", "scripts/check_autorelease.py",
    "scripts/check_watchdogs.py", "scripts/check_fixture_env.py",
    "scripts/check_gap_references.py", "scripts/check_div_routing.py",
    "scripts/check_sidebar_scan.py", "scripts/check_home_scan.py",
    "scripts/check_theme_config.py", "scripts/check_vocabulary.py",
    "scripts/check_settings_readers.py", "scripts/check_settings_parity.py",
    "scripts/check_experiments.py", "scripts/check_resize_deferral.py",
    "scripts/check_frame_signal_merge.py",
    "scripts/check_wire_event_vocabulary.py",
    "scripts/check_copied_counts.py", "scripts/focus_edge_gate.py",
    "scripts/attachment_route_gate.py", "scripts/check_build_graph.py", "scripts/check_layers.py",
    "scripts/check_e2e_sources.py", "scripts/check_build_switches.py",
    "scripts/check_header_state.py", "scripts/check_text_raster.py",
    "scripts/check_bundled_licenses.py",
]


def main(argv):
    branding = ""
    while argv:
        if argv[0] == "--branding-dir" and len(argv) > 1:
            branding, argv = argv[1], argv[2:]
        else:
            print("source_checks.sh: unknown argument %s" % argv[0],
                  file=sys.stderr)
            return 2
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    if not branding:
        branding = tempfile.mkdtemp(prefix="hanabi-branding.", dir="/tmp")
        made = subprocess.run(
            ["/usr/bin/python3", "scripts/branding.py", "--config",
             "resources/macos/branding.json", "generate", "--template",
             "resources/macos/Info.plist", "--output-dir", branding],
            cwd=ROOT)
        if made.returncode:
            return 2
    print("Running source checks...")
    # python3 off PATH for most of these, not /usr/bin: focus_edge_gate.py
    # and compare.py need Pillow, which the system interpreter on a stock
    # Mac doesn't have; the build's PATH carries an interpreter that does.
    commands = [
        ["/usr/bin/python3", "scripts/branding.py", "--config",
         "resources/macos/branding.json", "check", "--template",
         "resources/macos/Info.plist", "--output-dir", branding,
         "--root", "."],
        *[[ "/usr/bin/python3", "tests/test_%s.py" % name] for name in
          ("branding", "vocabulary", "submodule_pin", "compile_object",
           "e2e_sources", "make_step", "reference_store", "open_web_panel", "open_chat_provider",
           "muse_bridge", "muse_gadget", "butterfly")],
        *[["python3", check] for check in CHECKS],
        ["python3", "scripts/compare.py", "--selftest"],
        ["python3", "scripts/check_build_switches.py", "--selftest"],
        ["python3", "scripts/check_header_state.py", "--selftest"],
        ["python3", "scripts/check_text_raster.py", "--selftest"],
        ["python3", "scripts/check_layers.py", "--selftest"],
        ["python3", "scripts/check_bundled_licenses.py", "--selftest"],
        # The icon ink table must match the committed atlas
        # (afterhours_gaps.md #114).
        ["python3", "scripts/gen_icon_ink.py", "--check"],
        ["bash", "scripts/measure_launch.sh", "--selftest"],
        ["bash", "scripts/composer_parity_gate.sh", "--selftest"],
        ["bash", "scripts/composer_parity_gate.sh"],
    ]
    started = time.monotonic()

    def run(command):
        done = subprocess.run(command, cwd=ROOT, capture_output=True,
                              text=True)
        return done.returncode, done.stdout + done.stderr

    jobs = min(os.cpu_count() or 4, 12)
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(run, commands))
    rc = 0
    for code, output in results:
        sys.stdout.write(output)
        rc = rc or (1 if code else 0)
    print("source checks: %d checkers in %.2f s"
          % (len(commands), time.monotonic() - started))
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
