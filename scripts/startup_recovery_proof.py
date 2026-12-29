#!/usr/bin/env python3
"""Startup recovery against failures that really happen, then really end.

Three cold launches, each in its own home:

1. A named Butterfly with nothing on its port. The window counts a
   retry that's still refused, this script starts the real
   scripts/butterfly.py on that port, and the next Try again brings
   its service into the sidebar without a relaunch.
2. A local settings file the parser refuses. This script fixes the
   file while the card is up, and Try again reads it again.
3. The same refused file, with a saved tab and a remembered endpoint,
   where the reader borrows the bundled defaults instead. The layout
   and the endpoint on disk afterwards are what say the borrowing
   remembered nothing; a screenshot of sample data can't.

The scripted UI suite can't hold any of these, because a script
doesn't get to start a process or edit its own fixture halfway
through. Each launch signals that its card is up with a screenshot,
which is what this script waits for before changing the world.

    ~/bin/with-cores 4 zig build uitest-build
    /usr/bin/python3 scripts/startup_recovery_proof.py

Headless, loopback only, invented services, and no provider beyond a
model server address with nothing on it. Pictures land in
output/startup-recovery-proof/.
"""

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BROKEN = {"endpoints": [{"id": "studio", "name": "Studio",
                         "host": "https://127.0.0.1:9/x",
                         "mint_host": "mint.example.local",
                         "verifier": "service:example.prod"}]}


class ProofError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise ProofError(message)


def free_port():
    with socket.socket() as held:
        held.bind(("127.0.0.1", 0))
        return held.getsockname()[1]


def seed_home(work, name, settings):
    home = work / name
    held = home / "Library" / "Application Support" / "hanabi"
    held.mkdir(parents=True)
    (held / "settings.json").write_text(json.dumps(settings) + "\n")
    return home, held


def run_launch(exe, name, home, script_text, out, extra_env, while_up=None):
    script = out / (name + ".e2e")
    script.write_text(script_text)
    log = out / (name + ".log")
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("HANABI_", "XDG_"))}
    env.update({
        "HOME": str(home),
        "HANABI_CONFIG": str(home / "no-such-config.json"),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_MOCK_NOW": "1781524800",
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-startup-%d-1" % os.getpid(),
        "TZ": "UTC",
        **extra_env,
    })
    changer = None
    if while_up is not None:
        changer = threading.Thread(target=while_up, daemon=True)
        changer.start()
    with open(log, "wb") as handle:
        process = subprocess.Popen(
            [str(exe), "--e2e", str(script)], cwd=ROOT, env=env,
            stdout=handle, stderr=subprocess.STDOUT)
        try:
            code = process.wait(timeout=120)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            code = -1
    if changer is not None:
        changer.join(timeout=10)
    text = log.read_text(errors="replace")
    if code != 0:
        print("\n".join(text.splitlines()[-60:]))
        raise ProofError("%s failed with %s; log at %s" % (name, code, log))
    print("  %s: pass" % name)


def wait_for(path, seconds=30):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if path.is_file() and path.stat().st_size > 1000:
            return True
        time.sleep(0.05)
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "startup-recovery-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe), Path(args.out)
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build uitest-build" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-startup.", dir="/tmp"))
    base = {"window_width": 1100, "window_height": 760, "open_tabs": [],
            "active_tab": "", "theme": "dark"}
    butterfly = None
    butterfly_log = None
    try:
        # 1. Nothing on the port, then the real service on it.
        port = free_port()
        url = "http://127.0.0.1:%d" % port
        home, _ = seed_home(work, "butterfly", base)
        providers = work / "providers"
        providers.mkdir()
        (providers / "local-models.json").write_text(json.dumps({
            "id": "local-models", "name": "Local Models",
            "kind": "openai_compat",
            "base_url": "http://127.0.0.1:9/v1", "model": "small-one"}) + "\n")
        ready = out / "butterfly-card.png"

        def start_butterfly():
            nonlocal butterfly, butterfly_log
            require(wait_for(ready), "the recovery card never came up")
            service_home = work / "service-home"
            service_home.mkdir(parents=True, exist_ok=True)
            env = {k: v for k, v in os.environ.items()
                   if not k.startswith(("HANABI_", "XDG_"))}
            env["HOME"] = str(service_home)
            butterfly_log = open(out / "butterfly-service.log", "wb")
            butterfly = subprocess.Popen(
                [sys.executable or "/usr/bin/python3",
                 str(ROOT / "scripts" / "butterfly.py"), "start",
                 "--listen", "127.0.0.1:%d" % port, "--socket", "none",
                 "--providers-dir", str(providers), "--settings", "none",
                 "--name", "Desk", "--proxy-listen", "127.0.0.1:0"],
                cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE, stderr=butterfly_log, text=True)
            line = butterfly.stdout.readline()
            require(line and json.loads(line).get("ok"),
                    "Butterfly never printed its ready line: %r" % line)
            with urllib.request.urlopen(url + "/api/butterfly/health",
                                        timeout=5) as answer:
                require(json.loads(answer.read()).get("ok"),
                        "Butterfly's health didn't answer")

        run_launch(exe, "butterfly", home, f"""
wait_frames 40
expect_text "Hanabi couldn’t start its backend"
expect_text "didn't answer"
expect_text "One try didn't get through"
expect_no_text "LOCAL MODELS"
click_ui list_failure_retry
wait_frames 20
expect_text "2 tries didn't get through"
screenshot {ready}
wait_wall 8
click_ui list_failure_retry
wait_until_wall 15 expect_text "LOCAL MODELS"
expect_no_text "Hanabi couldn’t start its backend"
screenshot {out / "butterfly-recovered.png"}
""", out, {"HANABI_BUTTERFLY_URL": url,
           "HANABI_SETTINGS_JSON": str(home / "no-such-endpoints.json")},
                   while_up=start_butterfly)

        # 2. A refused file, fixed while the card is up.
        home, _ = seed_home(work, "local-file", base)
        settings_file = home / "endpoints.json"
        settings_file.write_text(json.dumps(BROKEN) + "\n")
        ready = out / "local-file-card.png"

        def fix_file():
            require(wait_for(ready), "the recovery card never came up")
            settings_file.write_text("{}\n")

        run_launch(exe, "local-file", home, f"""
wait_frames 40
expect_text "Hanabi couldn’t start its backend"
expect_text "must be a bare host"
screenshot {ready}
wait_wall 4
click_ui list_failure_retry
wait_until_wall 15 expect_text "profiling the disk"
expect_no_text "Hanabi couldn’t start its backend"
""", out, {"HANABI_SETTINGS_JSON": str(settings_file),
           "HANABI_BACKEND": "journal"}, while_up=fix_file)

        # 3. Borrowed defaults remember nothing.
        home, held = seed_home(work, "defaults", {
            **base, "open_tabs": ["saved-thread"],
            "active_tab": "saved-thread", "backend_endpoint": "studio"})
        settings_file = home / "endpoints.json"
        settings_file.write_text(json.dumps(BROKEN) + "\n")
        run_launch(exe, "defaults", home, f"""
wait_frames 40
expect_text "Hanabi couldn’t start its backend"
wait_wall 4
click_ui startup_recovery_defaults
wait_until_wall 15 expect_text "profiling the disk"
open_thread t2
wait_wall 4
screenshot {out / "defaults.png"}
""", out, {"HANABI_SETTINGS_JSON": str(settings_file),
           "HANABI_BACKEND": "journal"})
        layout = ""
        for candidate in held.iterdir():
            if candidate.suffix in (".json", ".bak"):
                layout += candidate.read_text(errors="replace")
        require("saved-thread" in layout,
                "the saved tab didn't survive borrowed defaults: %s"
                % [p.name for p in held.iterdir()])
        stored = json.loads((held / "settings.json").read_text())
        require(stored.get("backend_endpoint") == "studio",
                "borrowed defaults rewrote the endpoint: %r"
                % stored.get("backend_endpoint"))
        print("  defaults on disk: saved tab and studio endpoint kept")
    finally:
        if butterfly is not None and butterfly.poll() is None:
            butterfly.terminate()
            try:
                butterfly.wait(timeout=5)
            except subprocess.TimeoutExpired:
                butterfly.kill()
                butterfly.wait()
        if butterfly_log is not None:
            butterfly_log.close()
        shutil.rmtree(work, ignore_errors=True)
    print("startup recovery proof: pass; pictures in %s" % out)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except ProofError as error:
        print("startup recovery proof: %s" % error, file=sys.stderr)
        sys.exit(1)
