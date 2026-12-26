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
3. The same home once more, while this server holds a provider reply
   open for twelve seconds. Plain words and a file have to reach the
   backend in that window, and a second provider chat has to wait in
   the open rather than in a request nobody can see.
4. A separate home holding twenty-four stored chats, so the sidebar
   band can be photographed at the size a real history gives it. Its
   main chat carries an old stamp and two side chats carry emoji, so
   the same picture holds the order, the titles and the scrollbar.
5. One chat, opened, while this script plays the bridge and imports
   behind the window. The longer transcript and the new row have to
   arrive on their own, because that's what lets `make muse` open
   before it has finished importing.
6. Preview tabs on, a backend thread holding the preview slot, and
   real clicks down the Muse rows. Each chat has to get a panel of
   its own, the + included, because a sidebar click that quietly
   closes the conversation already open is a click nobody can trust.

Between the processes this script reads the store and the layout itself.
The layout may hold chat ids and nothing more: no address, no key, no
transcript. It also counts requests, because restoring a layout full of
provider chats has to make none at all, and a picture can't say that.

    export PATH="$HOME/zig016/zig-aarch64-macos-0.16.0:$PATH"
    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 4 /usr/bin/python3 scripts/chat_providers_proof.py \
        --exe output/dev/hanabi_uitest.exe

Pictures and logs land in output/chat-providers-proof/. A Mac whose screen
is locked, or whose shell has no Screen Recording grant, still runs every
process and says which pictures it couldn't take.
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

SLOW = """### The slow tomatoes finally answered

They were never in trouble. The nights were cold, the pots were wet, and
the plants were waiting for a week that felt like summer."""

HERBS = """### Herbs by the door, finally

Put the basil where you'll brush it on the way past. You'll water what
you notice, and you'll cook with what you can reach."""

# A real history's worth of side chats for the placement picture,
# newest first. Two titles open with the robot a real import brought
# in, because a replacement diamond in a row is exactly what this
# picture exists to catch.
PLACEMENT_TITLES = [
    "Balcony tomatoes, week one",
    "🤖 Cold Transmission",
    "🤖 animated podcast",
    "Herbs that survive August",
    "Two accounts that don't reconcile",
    "Refactoring the settlement job",
    "What to plant after the lettuce",
    "The ferry schedule, explained",
    "A better name for the release",
    "Reading the harvest ledger",
    "Cold nights and warm pots",
    "The queue that ate a message",
    "Packing for a rainy weekend",
    "How the sidebar should read",
    "Starter, fed and forgotten",
    "A trellis from spare cedar",
    "What the shadow comparison said",
    "Dinner from three containers",
    "The last of the cherry tomatoes",
    "Notes on a long-running turn",
    "Soil for next spring",
    "A window box for the kitchen",
    "Preserving the last peppers",
]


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
        slow = "take your time" in last.lower()
        reply = (SLOW if slow
                 else HERBS if "queued herbs" in last.lower()
                 else WATERING if "water" in last.lower()
                 else SOURDOUGH if "sourdough" in last.lower() else GARDEN)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        if slow:
            # Headers out, connection open, nothing else for twelve
            # seconds. The app has a real streamed turn in flight for
            # the whole window the busy-send script works in.
            self.wfile.flush()
            time.sleep(12)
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


def run_process(exe, script, home, settings, out, name, windowed=True,
                extra_env=None):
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
        **(extra_env or {}),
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
    for name in ("two_chats", "model_picker", "restored", "placement"):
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
        # The Muse web panel is the leftover this feature replaced: same
        # id, four links, and it shouldn't draw a second heading. Notes
        # stands beside it so the band can't pass by hiding every panel.
        settings.write_text(json.dumps({
            "chat_providers": [{
                "id": "muse", "name": "Muse", "kind": "openai_compat",
                "base_url": "http://127.0.0.1:%d/v1" % port,
                "api_key_env": "MUSE_API_KEY",
                "model": "muse-spark", "models": ["muse-spark"],
            }],
            "web_panels": [
                {"id": "muse", "name": "Muse",
                 "url": "http://127.0.0.1:%d/" % port,
                 "placement": "panel",
                 "links": [
                     {"id": "home", "name": "Home", "path": "/"},
                     {"id": "new", "name": "New chat", "path": "/new"},
                     {"id": "spaces", "name": "Spaces", "path": "/spaces"},
                     {"id": "library", "name": "Library", "path": "/library"},
                 ]},
                {"id": "notes", "name": "Notes",
                 "url": "http://127.0.0.1:%d/" % port,
                 "placement": "panel",
                 "links": [
                     {"id": "today", "name": "Today", "path": "/today"},
                     {"id": "archive", "name": "Archive", "path": "/archive"},
                 ]},
            ]}, indent=2) + "\n")
        print("=== chat providers proof: loopback completions server on %d ==="
              % port)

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
        got = run_process(exe, ROOT / "tests/restart/chat_providers_busy_send.e2e",
                          home, settings, out, "04-busy-send")
        if got is None:
            return 1
        shots.update(got)
        if len(chats()) != 5:
            print("the busy window sent %d completions requests, not two more"
                  % len(chats()))
            return 1
        garden = json.loads((store / "c1.json").read_text())
        bread = json.loads((store / "c2.json").read_text())
        if (len(garden["messages"]) != 6 or len(bread["messages"]) != 4
                or "Herbs by the door" not in garden["messages"][-1]["text"]
                or "slow tomatoes" not in bread["messages"][-1]["text"]):
            print("the slow turn or the chat behind it isn't in the store")
            return 1
        print("  the backend took both sends during the slow turn; the "
              "queued chat drained after it")

        # A separate home for the band at full size. The chats go in as
        # store files in the app's own format, because twenty-four
        # conversations through the composer would prove the composer
        # again and tell us nothing new about the sidebar.
        placed = work / "placed-home"
        placed_held = placed / "Library" / "Application Support" / "hanabi"
        placed_store = placed_held / "chat-providers" / "muse"
        placed_store.mkdir(parents=True)
        (placed_held / "settings.json").write_text(found.group(1) + "\n")
        # The main chat is nine days old beside side chats an hour
        # apart, so recency alone would bury it at the bottom of the
        # scroller. It carries the importer's own id, muse-main.
        seeded = [("muse-main", "Main chat", 1781524800 - 9 * 86400, False)]
        seeded += [("c%d" % (at + 1), title,
                    1781524800 - at * 3600, True)
                   for at, title in enumerate(PLACEMENT_TITLES)]
        for chat, title, when, human in seeded:
            (placed_store / (chat + ".json")).write_text(json.dumps({
                "version": 1, "provider": "muse", "chat": chat,
                "title": title, "title_is_human": human,
                "model": "muse-spark", "created_at": when - 600,
                "updated_at": when, "archived": False, "next_seq": 3,
                "preview": "A short answer, kept where it was had.",
                "messages": [
                    {"id": 1, "role": "user",
                     "text": "Can we pick this back up?",
                     "created_at": when - 600, "local_id": "", "complete": True},
                    {"id": 2, "role": "assistant",
                     "text": "A short answer, kept where it was had.",
                     "created_at": when, "local_id": "", "complete": True},
                ]}, indent=2) + "\n")
        got = run_process(
            exe, ROOT / "tests/restart/chat_providers_placement.e2e",
            placed, settings, out, "05-placement", windowed=False,
            extra_env={"HANABI_SHELL_DEMO": "multiplex:t2,t1",
                       "HANABI_OPEN": "t2", "HANABI_WIN_W": "1500",
                       "HANABI_WIN_H": "900"})
        if got is None:
            return 1
        if len(chats()) != 5:
            print("the placement process sent a completions request")
            return 1
        made = Path("/tmp/hanabi_chat_providers_placement.png")
        if made.is_file():
            shutil.move(str(made), out / "placement.png")
            print("  placement.png: twenty-four chats under Multiplexes")
        # The import behind the window. This script is the bridge: it
        # waits until the app says the old chat is on screen, then writes
        # the longer one and a new one into the store.
        late = work / "late-home"
        late_held = late / "Library" / "Application Support" / "hanabi"
        late_store = late_held / "chat-providers" / "muse"
        late_store.mkdir(parents=True)
        (late_held / "settings.json").write_text(found.group(1) + "\n")

        def stored(chat, title, messages, when=1781520000):
            return {"version": 1, "provider": "muse", "chat": chat,
                    "title": title, "title_is_human": False,
                    "model": "muse-spark", "created_at": when - 600,
                    "updated_at": when, "archived": False,
                    "next_seq": len(messages) + 1,
                    "preview": messages[-1][1],
                    "messages": [
                        {"id": at + 1, "role": role, "text": text,
                         "created_at": when - 600 + at, "local_id": "",
                         "complete": True}
                        for at, (role, text) in enumerate(messages)]}

        (late_store / "muse-main.json").write_text(json.dumps(stored(
            "muse-main", "Main chat",
            [("user", "How are the pots?"),
             ("assistant", "The pots are where you left them.")]), indent=2))
        ready = Path("/tmp/hanabi_chat_providers_late_ready.png")
        ready.unlink(missing_ok=True)
        Path("/tmp/hanabi_chat_providers_late_import.png").unlink(missing_ok=True)

        def bridge():
            for _ in range(600):
                if ready.is_file():
                    break
                time.sleep(0.1)
            (late_store / "muse-main.json").write_text(json.dumps(stored(
                "muse-main", "Main chat",
                [("user", "How are the pots?"),
                 ("assistant", "The pots are where you left them."),
                 ("user", "I bought another one"),
                 ("assistant", "And now there are four pots.")],
                when=1781523600), indent=2))
            (late_store / "muse-late.json").write_text(json.dumps(stored(
                "muse-late", "A chat the import brought",
                [("user", "Late?"), ("assistant", "Right on time.")],
                when=1781523600), indent=2))

        threading.Thread(target=bridge, daemon=True).start()
        got = run_process(
            exe, ROOT / "tests/restart/chat_providers_late_import.e2e",
            late, settings, out, "06-late-import", windowed=False,
            extra_env={"HANABI_OPEN": "t2", "HANABI_WIN_W": "1500",
                       "HANABI_WIN_H": "900"})
        if got is None:
            return 1
        made = Path("/tmp/hanabi_chat_providers_late_import.png")
        if made.is_file():
            shutil.move(str(made), out / "late-import.png")
            print("  late-import.png: the import arrived behind the window")

        # A home of its own again, because the claim is about the tabs
        # one window holds and a restored layout would muddy which
        # click put what where. Two stored chats are enough: the
        # script clicks each row, clicks the first row again, starts
        # a third chat from the +, and only then splits.
        panels = work / "panels-home"
        panels_held = panels / "Library" / "Application Support" / "hanabi"
        panels_store = panels_held / "chat-providers" / "muse"
        panels_store.mkdir(parents=True)
        panels_script = ROOT / "tests/restart/chat_providers_panels.e2e"
        panels_settings = re.search(r"^# settings:[ \t]*(.*)$",
                                    panels_script.read_text(), re.M)
        (panels_held / "settings.json").write_text(
            panels_settings.group(1) + "\n")
        (panels_store / "c1.json").write_text(json.dumps(stored(
            "c1", "Balcony tomatoes, week one",
            [("user", "Where should the tomatoes go?"),
             ("assistant", "The tomatoes want the deep pot, staked "
                           "before they ask for it.")]), indent=2))
        (panels_store / "c2.json").write_text(json.dumps(stored(
            "c2", "Sourdough that rises",
            [("user", "Is the starter ready?"),
             ("assistant", "The starter doubled overnight, so the "
                           "dough can start this morning.")],
            when=1781523600), indent=2))
        before = len(chats())
        got = run_process(exe, panels_script, panels, settings, out,
                          "07-panels")
        if got is None:
            return 1
        shots.update(got)
        if len(chats()) != before:
            print("the panels process sent a completions request")
            return 1
        made = out / "07-panels-sb_chat_new_muse.png"
        if made.is_file():
            shutil.move(str(made), out / "panels.png")
            print("  panels.png: two Muse chats side by side, the "
                  "preview and the new chat still in the strip")
        for name, shot in shots.items():
            print("  %s: %s" % (name, "captured" if shot else
                                 "not captured (locked screen, or no Screen "
                                 "Recording grant for this shell)"))
        print("chat providers proof: every process passed; logs in %s" % out)
        return 0
    finally:
        server.shutdown()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
