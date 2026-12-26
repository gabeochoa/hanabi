#!/usr/bin/env python3
"""Every pane keeps its own conversation, in a real window.

    zig build pane-identity-gate
    python3 scripts/pane_identity_gate.py --exe output/dev/hanabi_uitest.exe

The layout is the one that shipped the bug, imported the way a reader's
is: a Multiplex tab with siblings in the left split, two cells of three
tabs inside it, ordinary tabs on the right, and a configured provider
beside the mock backend. The script clicks a provider chat in the
sidebar, closes the tab beside it, and opens another one. Closing an
outer tab used to reset every Multiplex cell to that close's neighbour,
because the reconciliation asked only the outer strip whether a
conversation was open and a cell's tabs live in the document alone.

Nothing here is exotic, which is the point. A person found this by
opening the app and clicking a thread, while every headless split and
Multiplex script stayed green: none of them closed an outer tab with
cells on screen, and a title assertion couldn't have seen it anyway,
since the strips kept their own titles over somebody else's transcript.

The picture lands in output/pane-identity-gate/. A locked screen or a
shell without Screen Recording still runs the window and its assertions,
and says the picture it couldn't take.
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


def stored(chat, title, messages, when=1781520000):
    return {"version": 1, "provider": "muse", "chat": chat, "title": title,
            "title_is_human": False, "model": "muse-spark",
            "created_at": when - 600, "updated_at": when, "archived": False,
            "next_seq": len(messages) + 1, "preview": messages[-1][1],
            "messages": [
                {"id": at + 1, "role": role, "text": text,
                 "created_at": when - 600 + at, "local_id": "", "complete": True}
                for at, (role, text) in enumerate(messages)]}


def imported_layout():
    def panel(node, thread):
        return {"type": "panel", "id": node, "item": thread}

    def strip(node, children, selected):
        return {"type": "tabs", "id": node,
                "selected": children[selected]["id"], "children": children}

    threads = ["t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8", "t9",
               "t10", "r1", "r2"]
    items = {t: {"kind": "session", "session": t} for t in threads}
    # Distinct looks per cell, so the picture shows the themes holding
    # too rather than only the words.
    items["t1"]["theme"] = "Gerudo"
    items["t2"]["theme"] = "Indigo"
    group = {"type": "group", "id": "g1", "name": "ah", "lastFocus": "p3",
             "child": {"type": "split", "id": "sp2", "axis": "row",
                       "sizes": [0.5, 0.5], "children": [
                           strip("tb2", [panel("p1", "t4"), panel("p2", "t5"),
                                         panel("p3", "t1")], 2),
                           strip("tb3", [panel("p4", "t2"), panel("p5", "t8"),
                                         panel("p6", "t9")], 0)]}}
    left = strip("tb1", [group, panel("p7", "t6"), panel("p8", "t7"),
                         panel("p9", "r2")], 0)
    right = strip("tb4", [panel("p10", "t10"), panel("p11", "r1"),
                          panel("p12", "t3")], 2)
    return {"layout_document": {
                "schema": "someone.layout", "version": 1,
                "settings": {"allowDuplicateItems": False, "closedCap": 50,
                             "maxDepth": 4, "minFraction": 0.1},
                "items": items, "closed": [],
                "windows": [{"type": "group", "id": "w1",
                             "window": {"focus": "p12",
                                        "frame": [0, 0, 1700, 950],
                                        "sidebar": True},
                             "child": {"type": "split", "id": "sp1",
                                       "axis": "row", "sizes": [0.62, 0.38],
                                       "children": [left, right]}}]},
            "settings": {"sidebarCollapsed": False, "sidebarWidth": 280}}


class Sidecar(threading.Thread):
    """Photograph the window each capture receipt names."""

    def __init__(self, log, out):
        super().__init__(daemon=True)
        self.log, self.out = log, out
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
                    r"\[capture-receipt\] name=(\S+) .* window=(\d+) owned=1",
                    line)
                if receipt:
                    out = self.out / ("%s.png" % receipt.group(1))
                    tool = shlex.split(os.environ.get("HANABI_SCREENCAPTURE",
                                                      "screencapture"))
                    done = subprocess.run(
                        [*tool, "-x", "-o", "-l%s" % receipt.group(2), str(out)],
                        capture_output=True, text=True)
                    self.shots[receipt.group(1)] = (
                        done.returncode == 0 and out.is_file()
                        and out.stat().st_size > 10000)
            time.sleep(0.05)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "pane-identity-gate"))
    args = parser.parse_args()
    exe, out = Path(args.exe), Path(args.out)
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build pane-identity-gate" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-pane-identity.", dir="/tmp"))
    try:
        home = work / "home"
        held = home / "Library" / "Application Support" / "hanabi"
        store = held / "chat-providers" / "muse"
        store.mkdir(parents=True)
        (store / "family.json").write_text(json.dumps(stored(
            "family", "Create a family tree",
            [("user", "Create a family tree for Ada"),
             ("assistant", "Here is the family tree, with Ada at the top "
                           "and three generations below her.")]), indent=2))
        (store / "other.json").write_text(json.dumps(stored(
            "other", "Garden notes",
            [("user", "Garden?"), ("assistant", "Tomatoes in July.")],
            when=1781510000), indent=2))
        (held / "settings.json").write_text(json.dumps({
            "window_width": 1700, "window_height": 950, "open_tabs": [],
            "active_tab": "", "theme": "dark", "background": "smoke",
            "visual_migration": 1, "session_grouping": "status",
            "collapsed_sections": ["needs_you", "recent", "archived"]}) + "\n")
        layout = home / "imported.json"
        layout.write_text(json.dumps(imported_layout(), indent=1))
        settings = work / "settings.json"
        settings.write_text(json.dumps({
            "layout_file": str(layout),
            "chat_providers": [{
                "id": "muse", "name": "Muse", "kind": "openai_compat",
                "base_url": "http://127.0.0.1:9/v1",
                "api_key_env": "MUSE_API_KEY",
                "model": "muse-spark", "models": ["muse-spark"]}]}, indent=2))

        env = dict(os.environ)
        for knob in list(env):
            if knob.startswith(("HANABI_", "XDG_")) or knob == "MUSE_API_KEY":
                env.pop(knob)
        env.update({
            "HOME": str(home),
            "HANABI_CONFIG": str(home / "no-such-config.json"),
            "HANABI_SETTINGS_JSON": str(settings),
            "HANABI_CACHE_DIR": str(home / "cache"),
            "HANABI_TOKEN_FILE": str(home / "token.json"),
            "HANABI_BACKEND": "mock",
            "HANABI_E2E_WINDOWED": "1",
            "HANABI_E2E_TIMEOUT_SECONDS": "120",
            "HANABI_MOCK_NOW": "1781524800",
            "HANABI_PASTEBOARD_NAME": "hanabi-e2e-pane-identity-%d-1" % os.getpid(),
            "MUSE_API_KEY": "gate-key-that-goes-nowhere",
            "TZ": "UTC",
        })
        log = out / "pane-identity.log"
        sidecar = Sidecar(log, out)
        with open(log, "wb") as handle:
            process = subprocess.Popen(
                [str(exe), "--e2e",
                 str(ROOT / "tests/restart/pane_identity_multiplex_beside_a_split.e2e")],
                cwd=ROOT, env=env, stdout=handle, stderr=subprocess.STDOUT)
            sidecar.start()
            try:
                code = process.wait(timeout=240)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                code = -1
            time.sleep(0.3)
            sidecar.done.set()
            sidecar.join(timeout=5)
        text = log.read_text(errors="replace")
        if "imported 1 window(s)" not in text:
            print("pane identity gate: the layout didn't import, so the "
                  "window never held the shape this gate is about")
            return 1
        for line in text.splitlines():
            if "E2E ERROR" in line or "E2E FAIL" in line or "mismatch" in line:
                print("  " + line)
        if code != 0:
            print("pane identity gate: failed with %s; log at %s" % (code, log))
            return 1
        shot = sidecar.shots.get("composer_reply_input")
        print("pane identity gate: every pane kept its own conversation; "
              + ("picture at %s" % (out / "composer_reply_input.png") if shot else
                 "no picture (locked screen, or no Screen Recording grant)"))
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
