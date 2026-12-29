#!/usr/bin/env python3
"""Real-window delivery proof against a loopback HTTP server we own.

The server speaks the documented generic HTTP wire (docs/SERVER_API.md
section 3): catalog, transcript, whoami, events, chat and steer. Its one
thread is running, so sends steer. The first steer is committed and then
the connection is closed without a response -- the ambiguous failure.
The second steer is held open until the window has photographed itself.
A retry of the first must carry the same idempotency key; the server
answers the original reply and commits nothing new.

    zig build uitest-build
    python3 scripts/delivery_states_proof.py

Pictures, the window's log and what the server recorded land in
output/delivery-states-proof/. It opens a real window, so it wants a
Mac whose screen is awake; the windowed guard admits it because the
only address it may reach is the loopback one below.
"""
import argparse, json, os, socket, subprocess, sys, tempfile, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
parser.add_argument("--out", default=str(ROOT / "output" / "delivery-states-proof"))
args = parser.parse_args()
EXE, OUT = Path(args.exe), Path(args.out)
OUT.mkdir(parents=True, exist_ok=True)
NOW = int(time.time())
DROPPED = "Skip the archived folders."
HELD = "Use the smaller batch."
lock = threading.Lock()
state = {
    "messages": [
        {"id": "m1", "role": "user", "text": "Please tidy the import queue.", "created_at": NOW - 600},
        {"id": "m2", "role": "assistant", "text": "Working through the import queue now. The first pass is checking each folder before anything moves.", "created_at": NOW - 540},
    ],
    "by_key": {},       # idempotency_key -> assistant reply
    "requests": [],     # every POST /steer body, in arrival order
    "committed": [],    # texts actually committed, once each
    "fetches": [],
}
release = threading.Event()

def reply_for(text):
    if text == DROPPED:
        return {"id": "m3", "role": "assistant", "text": "Skipping the archived folders.", "created_at": NOW}
    return {"id": "m5", "role": "assistant", "text": "Using the smaller batch for the rest of the run.", "created_at": NOW}

class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send_json(self, obj, code=200):
        b = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)
    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/sessions":
            self.send_json({"sessions": [
                {"id": "s1", "title": "Import queue", "updated_at": NOW,
                 "status": "active", "preview": "Working through the import queue",
                 "attentionState": "running"},
                {"id": "s2", "title": "Weekly notes", "updated_at": NOW - 86400,
                 "status": "active", "preview": "Drafted on Monday"},
            ]})
        elif path == "/sessions/s1/messages":
            with lock:
                state["fetches"].append(self.path)
                msgs = list(state["messages"])
            self.send_json({"title": "Import queue", "hasMore": False, "attentionState": "running", "messages": msgs})
        elif path == "/sessions/s2/messages":
            self.send_json({"title": "Weekly notes", "messages": [
                {"id": "n1", "role": "user", "text": "Draft the weekly notes.", "created_at": NOW - 86400}]})
        elif path == "/whoami":
            self.send_json({"userId": "u1", "displayName": "Fixture Reader",
                            "counts": {"sessions": 2}})
        elif path.endswith("/events"):
            # A real SSE stream that simply has nothing to say.
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            try:
                while not release.is_set() or True:
                    time.sleep(0.5)
                    self.wfile.write(b": keepalive\n\n"); self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
        else:
            self.send_json({"error": "no such route"}, 404)
    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = json.loads(self.rfile.read(n) or b"{}")
        if self.path not in ("/steer", "/chat"):
            self.send_json({"error": "no such route"}, 404); return
        text = body.get("message", "")
        key = body.get("idempotency_key", "")
        with lock:
            state["requests"].append({"path": self.path, **body})
            seen = state["by_key"].get(key) if key else None
            if seen is None and text:
                seen = reply_for(text)
                if key: state["by_key"][key] = seen
                state["committed"].append(text)
                uid = "m4" if text == DROPPED else "m6"
                state["messages"].append({"id": uid, "role": "user", "text": text,
                                           "created_at": NOW,
                                           **({"idempotency_key": key} if key else {})})
                state["messages"].append(seen)
                first = True
            else:
                first = False
        if text == DROPPED and first:
            # Committed, then the connection dies: the client cannot know.
            self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                                       b"\x01\x00\x00\x00\x00\x00\x00\x00")
            self.connection.close(); return
        if text == HELD and first:
            release.wait(120)
        self.send_json(seen or {"id": "mx", "role": "assistant", "text": "Done.", "created_at": NOW})

server = ThreadingHTTPServer(("127.0.0.1", 0), H)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
base = f"http://127.0.0.1:{server.server_address[1]}"

states_png = OUT / "states.png"
final_png = OUT / "retried.png"
for p in (states_png, final_png): p.unlink(missing_ok=True)
def watcher():
    while not states_png.exists(): time.sleep(0.1)
    time.sleep(0.3); release.set()
threading.Thread(target=watcher, daemon=True).start()

after_checks = f'''
expect_text "Not sent"
expect_text "Retry"
expect_text "{DROPPED}"
expect_message_count 1 {DROPPED}
'''
retry_block = f'''
expect_text_drawn "Using the smaller batch" within=600
expect_text "Delivered"
click_ui msg_delivery_retry_btn
expect_text_drawn "Skipping the archived folders" within=600
expect_no_text "Not sent"
expect_outbox_retry_count s1 0
expect_message_count 1 {DROPPED}
expect_message_count 1 {HELD}
mouse_move 420 420
'''
script = OUT / "delivery.e2e"
script.write_text(f'''# settings: {{"window_width":1100,"window_height":760,"open_tabs":["s1"],"active_tab":"s1","theme":"dark","sidebar_collapsed":true}}
presented_begin
require_thread s1
wait_frames 14
expect_text "Working through the import queue"
click_ui composer_reply_input
wait_frames 6
type "{DROPPED}"
key ENTER
wait_frames 90
{after_checks}
click_ui composer_reply_input
wait_frames 6
type "{HELD}"
key ENTER
wait_frames 60
expect_text "Sending"
expect_presented states composer_bar transcript_scroll
capture_presented {states_png}
{retry_block}
wait_frames 30
expect_presented retried composer_bar transcript_scroll
capture_presented {final_png}
''')

work = Path(tempfile.mkdtemp(prefix="hanabi-delivery.", dir="/tmp"))
home = work / "home"; held = home / "Library/Application Support/hanabi"; held.mkdir(parents=True)
import re
found = re.search(r"^# settings:[ \t]*(.*)$", script.read_text(), re.M); assert found
(held / "settings.json").write_text(found.group(1) + "\n")
env = {k: v for k, v in os.environ.items() if not k.startswith(("HANABI_", "XDG_"))}
env.update({
    "HOME": str(home), "HANABI_CONFIG": str(home / "none.json"),
    "HANABI_SETTINGS_JSON": str(home / "no-endpoints.json"),
    "HANABI_CACHE_DIR": str(home / "cache"), "HANABI_TOKEN_FILE": str(home / "token.json"),
    "HANABI_BACKEND": "http", "HANABI_BASE_URL": base, "HANABI_STEER_PATH": "/steer",
    "HANABI_TOKEN": "loopback-fixture", "HANABI_OUTBOX_BACKOFF": "3600",
    "HANABI_E2E_WINDOWED": "1", "TZ": "UTC",
    "HANABI_PASTEBOARD_NAME": f"hanabi-e2e-delivery-{os.getpid()}-{int(time.time())}",
})
log = OUT / "delivery.log"
try:
    with open(log, "wb") as h:
        p = subprocess.Popen([str(EXE), "--e2e", str(script)], cwd=ROOT, env=env,
                             stdout=h, stderr=subprocess.STDOUT)
        code = p.wait(timeout=300)
finally:
    release.set(); server.shutdown()
record = {"requests": state["requests"], "committed": state["committed"],
          "transcript": [m["text"] for m in state["messages"]],
          "fetches": state["fetches"]}
(OUT / "recorded.json").write_text(json.dumps(record, indent=2) + "\n")
print(log.read_text(errors="replace")[-3000:])
print("window exit", code)
print(json.dumps(record, indent=2))
if code == 0:
    reqs = state["requests"]
    dropped = [r for r in reqs if r.get("message") == DROPPED]
    assert len(dropped) == 2, dropped
    assert dropped[0].get("idempotency_key") and \
        dropped[0]["idempotency_key"] == dropped[1]["idempotency_key"], dropped
    assert state["committed"].count(DROPPED) == 1, state["committed"]
    assert state["committed"].count(HELD) == 1, state["committed"]
    assert [m["text"] for m in state["messages"]].count(DROPPED) == 1
    assert all(r["path"] == "/steer" for r in reqs), reqs
    print("PROOF OK: steers on the steer route, same key on retry, "
          "each message committed once")
sys.exit(code)
