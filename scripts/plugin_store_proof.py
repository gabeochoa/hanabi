#!/usr/bin/env python3
"""The plugin store, end to end, in a real window.

Three processes against the reference store on a loopback port it picks:

1. A fresh home. The script types the store's address into Settings, searches
   the catalog, reads Thread Notes in detail, consents to its permissions,
   mounts it in the sidebar, the panel and picture in picture, saves a note
   through the bridge, and puts that note in the composer.
2. The same home again. Nothing is seeded, so the placements and the note can
   only have come from what the first process persisted.
3. A second fresh home that knows only the store's address. Install sync is
   the only way it can know about the plugin, its consent, or its placements.

Captures come from the window server by window number, during holds the
scripts declare, because the app's own screenshot path draws the Metal frame
and a native web view isn't in it. The floating panel is captured by its own
number for the same reason. Everything runs against the offline mock in
private homes; the only network is the reference store on this Mac.

    zig build plugin-store-gate
    python3 scripts/plugin_store_proof.py --exe output/dev/hanabi_uitest.exe
"""

import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Capture receipt widget -> the name its picture gets, per process.
SHOTS = {
    "first": {"settings_store_search_row": "01-catalog",
              "settings_store_description": "02-detail",
              "settings_store_consent_install": "03-consent",
              "plugin_panel": "04-mounted"},
    "second": {"plugin_panel": "05-restarted"},
    "synced": {"plugin_panel": "06-synced"},
}


def capture(window, out):
    out.parent.mkdir(parents=True, exist_ok=True)
    done = subprocess.run(["screencapture", "-x", "-o", "-l%d" % window, str(out)],
                          capture_output=True, text=True)
    return done.returncode == 0 and out.is_file() and out.stat().st_size > 10000


def png_size(path):
    with open(path, "rb") as handle:
        head = handle.read(24)
    if head[:8] != b"\x89PNG\r\n\x1a\n":
        return (0, 0)
    return struct.unpack(">II", head[16:24])


class Sidecar(threading.Thread):
    """Watch a log and photograph each window a receipt or proof line names."""

    def __init__(self, log, process, out):
        super().__init__(daemon=True)
        self.log, self.process, self.out = log, process, out
        self.done = threading.Event()
        self.shots = {}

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
                    r"\[capture-receipt\] name=(\S+) .* pid=(\d+) window=(\d+) owned=1", line)
                if receipt and receipt.group(1) in SHOTS[self.process]:
                    name = SHOTS[self.process][receipt.group(1)]
                    if capture(int(receipt.group(3)), self.out / (name + ".png")):
                        self.shots[name] = self.out / (name + ".png")
                pip = re.search(
                    r"\[plugin-proof\] placement=picture_in_picture .* window=(\d+)", line)
                if pip and self.process == "first" and "04b-picture-in-picture" not in self.shots:
                    time.sleep(0.6)  # let the note the script just saved paint
                    if capture(int(pip.group(1)), self.out / "04b-picture-in-picture.png"):
                        self.shots["04b-picture-in-picture"] = \
                            self.out / "04b-picture-in-picture.png"
            time.sleep(0.05)


def run_process(exe, script, home, out, name, extra_env=None):
    log = out / (name + ".log")
    env = {
        **os.environ,
        "HOME": str(home),
        "HANABI_CONFIG": str(home / "no-such-config.json"),
        "HANABI_SETTINGS_JSON": str(home / "no-such-endpoints.json"),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_BACKEND": "mock",
        "HANABI_E2E_WINDOWED": "1",
        "HANABI_MOCK_NOW": "1781524800",
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-plugin-store-%d-1" % os.getpid(),
        "TZ": "UTC",
        **(extra_env or {}),
    }
    env.pop("HANABI_STORE_URLS", None)
    env.update(extra_env or {})
    sidecar = Sidecar(log, name, out)
    with open(log, "wb") as handle:
        process = subprocess.Popen([str(exe), "--e2e", str(script)], cwd=ROOT, env=env,
                                   stdout=handle, stderr=subprocess.STDOUT)
        sidecar.start()
        try:
            code = process.wait(timeout=180)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            code = -1
        time.sleep(0.3)
        sidecar.done.set()
        sidecar.join(timeout=5)
    text = log.read_text(errors="replace")
    for line in text.splitlines():
        if "[plugin-proof]" in line or "E2E ERROR" in line or "TIMEOUT" in line:
            print("  " + line)
    if code != 0:
        print("plugin store proof: %s failed with %s; log at %s" % (name, code, log))
        print("\n".join(text.splitlines()[-40:]))
        return None
    print("  %s: pass" % name)
    return sidecar.shots


def seed(home, script):
    text = script.read_text()
    found = re.search(r"^# settings:[ \t]*(.*)$", text, re.M)
    settings = home / "Library" / "Application Support" / "hanabi"
    settings.mkdir(parents=True, exist_ok=True)
    if found:
        (settings / "settings.json").write_text(found.group(1) + "\n")
    return settings / "settings.json"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "plugin-store-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe), Path(args.out)
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build plugin-store-gate" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-plugin-proof.", dir="/tmp"))
    store = subprocess.Popen(
        [sys.executable, str(ROOT / "tools/reference_store/server.py"),
         "--port", "0", "--state", str(work / "store-state.json")],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        first_line = store.stdout.readline()
        found = re.search(r"http://127\.0\.0\.1:(\d+)", first_line)
        if not found:
            print("the reference store didn't start: %s" % first_line, file=sys.stderr)
            return 2
        url = "http://127.0.0.1:%s" % found.group(1)
        print("=== plugin store proof: %s, three real windows ===" % url)

        home, fresh = work / "home", work / "fresh"
        scripts = {}
        for name in ("first", "second", "synced"):
            source = ROOT / ("tests/restart/plugin_store_%s.e2e" % name)
            scripts[name] = work / source.name
            scripts[name].write_text(source.read_text().replace("@STORE_URL@", url))
        settings = seed(home, scripts["first"])
        seed(fresh, scripts["synced"])

        shots = {}
        got = run_process(exe, scripts["first"], home, out, "first")
        if got is None:
            return 1
        shots.update(got)

        held = json.loads(settings.read_text())
        assert held.get("store_urls") == [url], held.get("store_urls")
        installs = json.loads(held["plugin_installs_json"])
        assert len(installs) == 1 and installs[0]["placements"] == \
            ["sidebar", "panel", "picture_in_picture"], installs
        with urllib.request.urlopen(url + "/api/v1/installs", timeout=5) as answer:
            synced = json.loads(answer.read())["installs"]
        assert len(synced) == 1 and sorted(synced[0]["placements"]) == \
            ["panel", "picture_in_picture", "sidebar"], synced
        print("  the store holds one install record with all three placements")

        for name, where, env in (("second", home, None),
                                 ("synced", fresh, {"HANABI_STORE_URLS": url})):
            got = run_process(exe, scripts[name], where, out, name, env)
            if got is None:
                return 1
            shots.update(got)

        wanted = ["01-catalog", "02-detail", "03-consent", "04-mounted",
                  "04b-picture-in-picture", "05-restarted", "06-synced"]
        missing = [n for n in wanted if n not in shots]
        for name in wanted:
            if name in shots:
                print("  capture %s %dx%d %s" % (name, *png_size(shots[name]), shots[name]))
        if missing:
            print("plugin store proof: no capture for %s" % ", ".join(missing))
            return 1
        print("plugin store proof: browse, consent, three placements, restart and sync")
        return 0
    finally:
        store.terminate()
        try:
            store.wait(timeout=5)
        except subprocess.TimeoutExpired:
            store.kill()
        if os.environ.get("HANABI_PLUGIN_PROOF_KEEP") == "1":
            print("kept %s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
