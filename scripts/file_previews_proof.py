#!/usr/bin/env python3
"""File previews in a real window, where the page view actually exists.

The headless scripts hold the rooms and the tallies. This proof opens the
window a reader would see: a Mermaid flowchart, a notebook and an HTML page
from the changed-files panel, then the page's own Find. The page's script
tries to rename its heading and fetch a server, so a heading that still says
what the file wrote is the sandbox holding, not a claim about it. A font
artifact closes the set, wearing its own face.

    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 2 /usr/bin/python3 scripts/file_previews_proof.py \
        --exe output/dev/hanabi_uitest.exe

Pictures and logs land in output/file-previews-proof/. The conversations and
files are the invented mock fixtures.
"""

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def capture(window, out):
    tool = shlex.split(os.environ.get("HANABI_SCREENCAPTURE", "screencapture"))
    done = subprocess.run([*tool, "-x", "-o", "-l%d" % window, str(out)],
                          capture_output=True, text=True)
    return done.returncode == 0 and out.is_file() and out.stat().st_size > 10000


class Sidecar(threading.Thread):
    def __init__(self, log, out):
        super().__init__(daemon=True)
        self.log, self.out, self.done, self.shots = log, out, threading.Event(), {}

    def run(self):
        seen = set()
        while not self.done.is_set():
            try:
                lines = self.log.read_text(errors="replace").splitlines()
            except OSError:
                lines = []
            for line in lines:
                if line in seen:
                    continue
                seen.add(line)
                receipt = re.search(
                    r"\[capture-receipt\] name=(\S+) .* window=(\d+) owned=1", line)
                if receipt:
                    self.shots[receipt.group(1)] = capture(
                        int(receipt.group(2)),
                        self.out.with_name("%s-%s.png" % (self.out.stem, receipt.group(1))))
            time.sleep(0.05)


def run_process(exe, script, home, out, name, extra):
    log = out / (name + ".log")
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("HANABI_", "XDG_"))}
    env.update({
        "HOME": str(home), "HANABI_CONFIG": str(home / "no.json"),
        "HANABI_SETTINGS_JSON": str(home / "no-endpoints.json"),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_BACKEND": "mock", "HANABI_E2E_WINDOWED": "1",
        "HANABI_MOCK_NOW": "1781524800", "TZ": "UTC",
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-previews-%d" % os.getpid(),
        "HANABI_OPEN": "t1",
    })
    env.update(extra)
    sidecar = Sidecar(log, out / (name + ".png"))
    with open(log, "wb") as handle:
        process = subprocess.Popen([str(exe), "--e2e", str(script)], cwd=ROOT,
                                   env=env, stdout=handle, stderr=subprocess.STDOUT)
        sidecar.start()
        try:
            code = process.wait(timeout=240)
        except subprocess.TimeoutExpired:
            process.kill(); process.wait(); code = -1
        time.sleep(0.3); sidecar.done.set(); sidecar.join(timeout=5)
    text = log.read_text(errors="replace")
    for line in text.splitlines():
        if "E2E ERROR" in line or "E2E FAIL" in line or "html-preview-proof" in line:
            print("  " + line)
    if code != 0:
        print("file previews proof: %s failed with %s; log at %s" % (name, code, log))
        print("\n".join(text.splitlines()[-40:]))
        return None
    print("  %s: pass, shots %s" % (name, sidecar.shots))
    return sidecar.shots


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "file-previews-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe).resolve(), Path(args.out).resolve()
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-file-previews.", dir="/tmp"))
    try:
        homes = {}
        for name in ("files", "font"):
            home = work / name
            held = home / "Library/Application Support/hanabi"
            held.mkdir(parents=True)
            (held / "settings.json").write_text(json.dumps({
                "window_width": 1280, "window_height": 860, "open_tabs": [],
                "active_tab": "", "theme": "dark"}) + "\n")
            homes[name] = home

        files = out / "files.e2e"
        files.write_text("""
require_thread t1
resize 1280 860
wait_frames 16
click_ui composer_changes
wait_frames 12
click_ui changes_file_3
wait_frames 12
click_ui changes_preview
wait_frames 20
assert_ui diagram_canvas hidden=false
mouse_move 1200 820
wait_frames 20
capture_receipt diagram_canvas
wait_wall 3
key ESCAPE
wait_frames 10
click_ui composer_changes
wait_frames 12
click_ui changes_file_2
wait_frames 12
click_ui changes_preview
wait_frames 20
expect_text_drawn "Shadow run, in numbers" within=200
mouse_move 1200 820
wait_frames 20
capture_receipt artifact_preview
wait_wall 3
key ESCAPE
wait_frames 10
click_ui composer_changes
wait_frames 12
click_ui changes_file_1
wait_frames 12
click_ui changes_preview
wait_frames 20
expect_html_preview within=600
wait_wall 2
key CMD+F
wait_frames 12
click_ui artifact_find_input
wait_frames 6
set_clipboard rain credit
key CMD+V
wait_frames 20
expect_text "1 of 5"
expect_html_preview find=1 within=600
mouse_move 1200 820
wait_frames 20
capture_receipt html_preview
wait_wall 3
key ESCAPE
wait_frames 8
key ESCAPE
wait_frames 16
expect_html_preview gone within=300
""")
        if run_process(exe, files, homes["files"], out, "01-files",
                       {"HANABI_CHANGES_DEMO": "previews"}) is None:
            return 1

        font = out / "font.e2e"
        font.write_text("""
require_thread t1
resize 1280 860
wait_frames 16
click_text "AtkinsonHyperlegible-Regular.ttf"
expect_text_drawn "Atkinson Hyperlegible" within=300
wait_frames 20
mouse_move 1200 820
wait_frames 20
capture_receipt font_preview
wait_wall 3
""")
        if run_process(exe, font, homes["font"], out, "02-font",
                       {"HANABI_ARTIFACT_DEMO": "previews"}) is None:
            return 1
        print("file previews proof: PASS (pictures in %s)" % out)
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
