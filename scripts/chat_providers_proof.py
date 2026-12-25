#!/usr/bin/env python3
"""Native provider chats, end to end, in a real window.

A loopback server this script owns speaks the OpenAI-shaped completions
API, and a private home stands in for the reader. Two processes:

1. A fresh home with the mock backend and one configured provider. The
   script starts a chat from the MUSE heading's +, types in the real
   composer, then makes a second chat and Option-clicks it into a split.
   Both replies stream as markdown, and the window mounts zero web views.
2. The same home again, with nothing reseeded. The split and both
   transcripts can only have come from the store and layout the first
   process wrote. The model picker asks the server what it serves, and
   one follow-up proves the history goes back exactly once.

Between the processes this script reads the store and the layout itself.
The layout may hold chat ids and nothing more: no address, no key, no
transcript. It also counts requests, because restoring a layout full of
provider chats has to make none at all, and a picture can't say that.

    export PATH="$HOME/zig016/zig-aarch64-macos-0.16.0:$PATH"
    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 4 /usr/bin/python3 scripts/chat_providers_proof.py \
        --exe output/dev/hanabi_uitest.exe

Pictures and logs land in output/chat-providers-proof/. A Mac whose screen
is locked, or whose shell has no Screen Recording grant, still runs both
processes and says which pictures it couldn't take.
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
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEY = "proof-key-that-must-not-land-anywhere"
REQUESTS = []
LOCK = threading.Lock()

GARDEN = """## A balcony garden that earns its space

Six hours of sun is plenty for the crops that taste best picked minutes
before dinner. Start with three containers rather than a whole railing.

- **Cherry tomatoes** in the deepest pot, staked before they ask for it
- **Cut-and-come-again lettuce**, resown every three weeks
- **Herbs together**, basil nearest the door

Seattle July does most of the work for you. Your job is steady water and
not planting the tomatoes until the nights stay above 50 degrees.

```text
mid-May   tomatoes out
June      first lettuce, resow
July      water deeply, harvest daily
```"""

SOURDOUGH = """## Fix the proof before the recipe

Dense sourdough is almost always a fermentation problem wearing a recipe
costume. Before you change flour or hydration, check the two things that
decide whether the dough ever had a chance.

1. **The starter.** It should double within six hours of feeding, and
   smell fruity rather than sharp.
2. **The bulk ferment.** You're looking for about 50 percent rise, a
   domed top, and bubbles at the edges. The clock is a suggestion; the
   dough isn't.

Bake the same recipe three times with only the ferment changing. You'll
learn more from that than from three new recipes."""

WATERING = """### Water deeply, then wait

In July, soak each pot until water runs from the drainage holes, then
leave it until the top inch feels dry. On a sunny balcony that usually
means every morning for the tomatoes and every other day for the herbs.
Shallow daily sips are what make roots lazy and lettuce bitter."""


class Provider(BaseHTTPRequestHandler):
    def do_GET(self):
        with LOCK:
            REQUESTS.append({"method": "GET", "path": self.path,
                             "auth": self.headers.get("Authorization", "")})
        if self.path != "/v1/models":
            self.send_response(404)
            self.end_headers()
            return
        body = json.dumps({"data": [{"id": "muse-spark"},
                                     {"id": "muse-spark-mini"}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        payload = json.loads(self.rfile.read(length) or b"{}")
        with LOCK:
            REQUESTS.append({"method": "POST", "path": self.path,
                             "auth": self.headers.get("Authorization", ""),
                             "accept": self.headers.get("Accept", ""),
                             "body": payload})
        if self.path != "/v1/chat/completions":
            self.send_response(404)
            self.end_headers()
            return
        last = payload.get("messages", [{}])[-1].get("content", "")
        reply = (WATERING if "water" in last.lower()
                 else SOURDOUGH if "sourdough" in last.lower() else GARDEN)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        # Several chunks with real pauses, split wherever they fall. A
        # reply that arrived in one write wouldn't prove streaming, and
        # the parser shouldn't get to assume tidy boundaries either.
        for at in range(0, len(reply), 90):
            piece = reply[at:at + 90]
            frame = "data: %s\n\n" % json.dumps(
                {"choices": [{"delta": {"content": piece}}]})
            self.wfile.write(frame.encode())
            self.wfile.flush()
            time.sleep(0.08)
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()

    def log_message(self, *args):
        pass


def capture(window, out):
    out.parent.mkdir(parents=True, exist_ok=True)
    tool = shlex.split(os.environ.get("HANABI_SCREENCAPTURE", "screencapture"))
    done = subprocess.run([*tool, "-x", "-o", "-l%d" % window, str(out)],
                          capture_output=True, text=True)
    return done.returncode == 0 and out.is_file() and out.stat().st_size > 10000


class Sidecar(threading.Thread):
    """Watch a log and photograph the window each capture receipt names."""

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
                    out = self.out.with_name(
                        "%s-%s.png" % (self.out.stem, receipt.group(1)))
                    self.shots[receipt.group(1)] = capture(
                        int(receipt.group(2)), out)
            time.sleep(0.05)


def run_process(exe, script, home, settings, out, name, windowed=True):
    log = out / (name + ".log")
    env = dict(os.environ)
    # A private home only counts if nothing in the environment points
    # back out of it, so every path-shaped knob goes first.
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
        **({"HANABI_E2E_WINDOWED": "1"} if windowed else {}),
        "HANABI_MOCK_NOW": "1781524800",
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-chat-providers-%d-1" % os.getpid(),
        "MUSE_API_KEY": KEY,
        "TZ": "UTC",
    })
    sidecar = Sidecar(log, out / (name + ".png"))
    with open(log, "wb") as handle:
        process = subprocess.Popen(
            [str(exe), "--e2e", str(script)], cwd=ROOT, env=env,
            stdout=handle, stderr=subprocess.STDOUT)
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
    for line in text.splitlines():
        if "E2E ERROR" in line or "E2E FAIL" in line:
            print("  " + line)
    if KEY in text:
        print("chat providers proof: the key reached the log")
        return None
    if code != 0:
        print("chat providers proof: %s failed with %s; log at %s"
              % (name, code, log))
        print("\n".join(text.splitlines()[-50:]))
        return None
    print("  %s: pass" % name)
    return sidecar.shots


def chats():
    with LOCK:
        return [r for r in REQUESTS if r["method"] == "POST"]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "chat-providers-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe), Path(args.out)
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    for name in ("two_chats", "model_picker", "restored"):
        Path("/tmp/hanabi_chat_providers_%s.png" % name).unlink(missing_ok=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-chat-proof.", dir="/tmp"))
    server = ThreadingHTTPServer(("127.0.0.1", 0), Provider)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        home = work / "home"
        held = home / "Library" / "Application Support" / "hanabi"
        held.mkdir(parents=True)
        first = ROOT / "tests/restart/chat_providers_first.e2e"
        found = re.search(r"^# settings:[ \t]*(.*)$", first.read_text(), re.M)
        (held / "settings.json").write_text(found.group(1) + "\n")
        settings = work / "settings.json"
        settings.write_text(json.dumps({"chat_providers": [{
            "id": "muse", "name": "Muse", "kind": "openai_compat",
            "base_url": "http://127.0.0.1:%d/v1" % port,
            "api_key_env": "MUSE_API_KEY",
            "model": "muse-spark", "models": ["muse-spark"],
        }]}, indent=2) + "\n")
        print("=== chat providers proof: loopback completions server on %d, "
              "two real windows ===" % port)

        shots = {}
        got = run_process(exe, first, home, settings, out, "01-two-chats")
        if got is None:
            return 1
        shots.update(got)

        sent = chats()
        if len(sent) != 2:
            print("expected two completions requests, saw %d" % len(sent))
            return 1
        for request in sent:
            body = request["body"]
            if (request["auth"] != "Bearer " + KEY or body.get("stream") is not True
                    or body.get("model") != "muse-spark"
                    or len(body.get("messages", [])) != 1):
                print("a completions request wasn't the published shape")
                return 1
        print("  two requests, bearer key from the environment, stream true")
        store = held / "chat-providers" / "muse"
        garden = json.loads((store / "c1.json").read_text())
        bread = json.loads((store / "c2.json").read_text())
        if (len(garden["messages"]) != 2 or len(bread["messages"]) != 2
                or "balcony garden" not in garden["messages"][1]["text"]
                or garden["model"] != "muse-spark"
                or not garden["title"].startswith("Help me plan")):
            print("the store doesn't hold the two chats the window showed")
            return 1
        for path in store.iterdir():
            if KEY in path.read_text() or "127.0.0.1" in path.read_text():
                print("the store kept a key or an address: %s" % path.name)
                return 1
        layout = (held / "layout-document.json").read_text()
        for forbidden in ("127.0.0.1", "http", KEY, "balcony", "sourdough"):
            if forbidden in layout:
                print("the layout stored more than ids (%r)" % forbidden)
                return 1
        if "cp4_muse_c1" not in layout or "cp4_muse_c2" not in layout:
            print("the layout doesn't hold both chat ids")
            return 1
        print("  the store holds both chats; the layout holds ids and no more")

        got = run_process(exe, ROOT / "tests/restart/chat_providers_second.e2e",
                          home, settings, out, "02-restarted")
        if got is None:
            return 1
        shots.update(got)
        sent = chats()
        # Three total is the whole claim: a request during restore plus
        # the follow-up would make four.
        if len(sent) != 3:
            print("expected one follow-up request after restart, saw %d total"
                  % len(sent))
            return 1
        history = [m["content"] for m in sent[2]["body"]["messages"]]
        if (len(history) != 3
                or sum("vegetable garden" in h for h in history) != 1
                or sum("balcony garden that earns" in h for h in history) != 1
                or "water" not in history[-1]):
            print("the follow-up didn't carry the garden history exactly once")
            return 1
        with LOCK:
            models = [r for r in REQUESTS if r["path"] == "/v1/models"]
        if not models:
            print("the model picker never asked the server")
            return 1
        garden = json.loads((store / "c1.json").read_text())
        if len(garden["messages"]) != 4:
            print("the follow-up isn't in the store")
            return 1
        print("  restore asked nothing; the follow-up carried history once")
        # There's no web view in any pane, so the app's own frame is the
        # whole window. The window-server pictures above are a bonus
        # when this shell has the grant; these always land.
        got = run_process(exe, ROOT / "tests/restart/chat_providers_capture.e2e",
                          home, settings, out, "03-capture", windowed=False)
        if got is None:
            return 1
        if len(chats()) != 3:
            print("the capture process sent a completions request")
            return 1
        for name in ("model_picker", "restored"):
            made = Path("/tmp/hanabi_chat_providers_%s.png" % name)
            if made.is_file():
                shutil.move(str(made), out / ("%s.png" % name))
                print("  %s.png: app frame captured" % name)
        for name, shot in shots.items():
            print("  %s: %s" % (name, "captured" if shot else
                                 "not captured (locked screen, or no Screen "
                                 "Recording grant for this shell)"))
        print("chat providers proof: both processes passed; logs in %s" % out)
        return 0
    finally:
        server.shutdown()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
