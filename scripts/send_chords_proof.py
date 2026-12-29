#!/usr/bin/env python3
"""The send chords, end to end, against the journal wire on loopback.

The in-process mock can't prove a send happened, because a mock send
never leaves the process. This script owns a loopback server instead:
it mints the credential, answers the catalog and its feed, attaches,
pages, and records every verb and HTTP post the client actually
sends, all in the shapes docs/SERVER_API.md documents. The app then
sends its way down the list, wraps past the end, starts a thread in
the background, and works a real server queue, while this script
checks that the words it was told about are the words that arrived.

The scripted app here is headless on purpose. A windowed scripted run
refuses every backend but the offline mock, because real input into a
real window must not be able to reach a real backend, and this script
isn't going to weaken that guard for a picture. The same flows run in
a real window against the mock; this run is the one that proves what
left the client.

What the run asserts, between the app and this script:

1. Command-Return sent the first thread's message as `input` on its
   own subscription and opened the next thread in the list.
2. Command-Option-Return sent the second thread's message and opened
   a new thread, and sending past the last thread wrapped to one too.
3. A background start left as `create` plus the HTTP first message,
   the server lists the new thread, and the composer stayed on an
   empty draft instead of following the create.
4. Option-Up took a queued message off this server's queue with
   `remove_queued`, Return put the edited words back as `input`, and
   Control-Return delivered them with a bare `interrupt` while the
   draft under it never reached the server at all.

What this can't prove, and doesn't claim: a configured backend's own
queue -- how it orders a racing turn, or what its catalog does with a
thread created a second ago. No provider was configured on the
machine this was written on, and minting credentials for a proof
wasn't on the table.

    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 2 /usr/bin/python3 scripts/send_chords_proof.py \
        --exe output/dev/hanabi_uitest.exe

Pictures, logs and the recorded verbs land in
output/send-chords-proof/.
"""

import argparse
import base64
import hashlib
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path
from urllib.parse import parse_qs, urlparse

ROOT = Path(__file__).resolve().parent.parent
CLOCK = 1798497600000  # a fixed evening, so the ages don't drift
LOCK = threading.Lock()
VERBS = []          # every command the client sent, auth stripped
FEEDS = []          # held catalog-feed connections, for delta pushes
SESSIONS = {}
CREATED = [0]


def frame(seq, event, at=None):
    return {"seq": seq, "created_at_unix_ms": at or CLOCK + seq * 60000,
            "event": event}


def turn(seq, question, answer, run):
    return [
        frame(seq, {"type": "user_input", "text": question}),
        frame(seq + 1, {"type": "block", "run": run, "call": 1, "index": 0,
                        "block": {"kind": "text", "text": answer}}),
        frame(seq + 2, {"type": "run_finished", "run": run,
                        "outcome": {"outcome": "completed"}}),
    ]


def seed_list():
    SESSIONS.clear()
    for sid, title, at, q, a in (
            ("retry-cap", "Fix the retry cap", 900000,
             "The sender keeps retrying past the point where the queue has already moved on. Cap it at three?",
             "Capped at three. The sender gives up after the third attempt and says so in the row instead of spinning."),
            ("harvest-ledger", "Reconcile the harvest ledger", 600000,
             "Why is the orchard total short by twelve crates?",
             "A late credit landed after the cycle closed."),
            ("release-notes", "Draft the release notes", 300000,
             "What shipped this week?",
             "Three fixes and the quieter sidebar.")):
        SESSIONS[sid] = {"title": title, "activity": CLOCK + at,
                         "frames": turn(1, q, a, 1), "running": False,
                         "queue": []}


def seed_queue():
    SESSIONS.clear()
    frames = turn(1, "Drain the import queue, oldest first.",
                  "Working through it now, oldest first.", 1)
    # The run is still going in the snapshot's telling, and the
    # journal holds the queued follow-up whole, which is what lets
    # the client seed an edit from it.
    frames = frames[:2] + [frame(3, {"type": "user_input",
                                      "text": "Skip the archived folders."})]
    SESSIONS["import-queue"] = {
        "title": "Import queue", "activity": CLOCK + 900000,
        "frames": frames, "running": True,
        "queue": [{"input": 3, "preview": "Skip the archived folders.",
                   "apply": "end_of_turn"}]}


def catalog_row(sid):
    held = SESSIONS[sid]
    return {"session_id": sid, "title": held["title"], "title_is_human": True,
            "last_seq": held["frames"][-1]["seq"] if held["frames"] else 0,
            "running": held["running"],
            "control_modes": [], "hidden": False,
            "resolved_status": {"kind": "running" if held["running"] else "idle"},
            "last_activity_unix_ms": held["activity"],
            "last_event_unix_ms": held["activity"],
            "last_run_complete_unix_ms": held["activity"]}


def catalog_rows():
    return [catalog_row(sid) for sid in
            sorted(SESSIONS, key=lambda s: -SESSIONS[s]["activity"])]


# --- the wire ---------------------------------------------------------------

def read_exact(conn, count):
    data = b""
    while len(data) < count:
        chunk = conn.recv(count - len(data))
        if not chunk:
            raise EOFError
        data += chunk
    return data


def read_frame(conn):
    first, second = read_exact(conn, 2)
    opcode = first & 0x0F
    length = second & 0x7F
    if length == 126:
        length = struct.unpack("!H", read_exact(conn, 2))[0]
    elif length == 127:
        length = struct.unpack("!Q", read_exact(conn, 8))[0]
    mask = read_exact(conn, 4) if second & 0x80 else b""
    payload = bytearray(read_exact(conn, length))
    if mask:
        for i in range(length):
            payload[i] ^= mask[i % 4]
    if opcode == 8:
        raise EOFError
    if opcode != 1:
        return None
    return json.loads(payload.decode())


def send_frame(conn, value):
    payload = json.dumps(value, separators=(",", ":")).encode()
    if len(payload) < 126:
        header = bytes([0x81, len(payload)])
    elif len(payload) <= 65535:
        header = bytes([0x81, 126]) + struct.pack("!H", len(payload))
    else:
        header = bytes([0x81, 127]) + struct.pack("!Q", len(payload))
    conn.sendall(header + payload)


def http(conn, status, body, kind="application/json"):
    if isinstance(body, str):
        body = body.encode()
    conn.sendall(
        f"HTTP/1.1 {status}\r\nContent-Type: {kind}\r\n"
        f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode()
        + body)


def serve(conn):
    with conn:
        request = b""
        while b"\r\n\r\n" not in request:
            chunk = conn.recv(4096)
            if not chunk:
                return
            request += chunk
        head, body = request.split(b"\r\n\r\n", 1)
        lines = head.decode(errors="replace").split("\r\n")
        method, target, _ = lines[0].split(" ", 2)
        headers = {}
        for line in lines[1:]:
            if ":" in line:
                key, value = line.split(":", 1)
                headers[key.lower()] = value.strip()
        # This server is the endpoint's forward proxy, so HTTP arrives in
        # absolute form for hosts that aren't here.
        if target.startswith("http://"):
            parsed = urlparse(target)
            host, target = parsed.hostname, parsed.path + (
                "?" + parsed.query if parsed.query else "")
        else:
            host = headers.get("host", "").split(":")[0]
        if "upgrade" not in headers.get("connection", "").lower():
            return serve_http(conn, host, method, target, headers, body)
        accept = base64.b64encode(hashlib.sha1(
            (headers["sec-websocket-key"]
             + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        conn.sendall((
            "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n").encode())
        send_frame(conn, {"sub": 0, "msg": {
            "type": "connection_hello",
            "capabilities": ["mux_v1", "corr_v1"]}})
        attached = None
        try:
            while True:
                envelope = read_frame(conn)
                if envelope is None:
                    continue
                sub = envelope.get("sub", 0)
                command = dict(envelope.get("payload", {}))
                auth = command.pop("auth", None)
                with LOCK:
                    VERBS.append({**command, "_sub": sub, "_auth": bool(auth),
                                  "_attached": attached})
                attached = command.get("session_id", attached) \
                    if command.get("cmd") == "attach" else attached
                answer(conn, sub, command, attached)
        except (EOFError, OSError, ValueError):
            return



def serve_http(conn, host, method, target, headers, body):
    length = int(headers.get("content-length", "0") or 0)
    while len(body) < length:
        body += conn.recv(length - len(body))
    if host == "mint.example":
        with LOCK:
            VERBS.append({"cmd": "_mint", "_path": target})
        return http(conn, "200 OK", "loopback-credential", "text/plain")
    parsed = urlparse(target)
    parts = [p for p in parsed.path.split("/") if p]
    with LOCK:
        VERBS.append({"cmd": "_http", "_method": method, "_path": parsed.path,
                      "_body": body[:length].decode(errors="replace")})
        if len(parts) == 3 and parts[0] == "sessions" and parts[2] == "messages" \
                and method == "POST" and parts[1] in SESSIONS:
            # A create's first message: journal it as a finished turn,
            # the way a server that ran it would leave the journal.
            posted = json.loads(body[:length] or b"{}")
            text = posted["messages"][0]["text"]
            held = SESSIONS[parts[1]]
            at = (held["frames"][-1]["seq"] + 1) if held["frames"] else 1
            held["frames"] += turn(at, text, "Started, and the first pass is done.", 9)
            held["activity"] += 100000
            return http(conn, "202 Accepted", json.dumps({"input_ids": [at]}))
        if len(parts) == 3 and parts[0] == "sessions" and parts[2] == "events":
            query = parse_qs(parsed.query)
            cursor = int(query.get("cursor", ["0"])[0])
            limit = int(query.get("limit", ["500"])[0])
            held = SESSIONS.get(parts[1])
            frames = [f for f in (held or {}).get("frames", [])
                      if f["seq"] > cursor][:limit]
            more = bool(held) and bool(frames) and \
                frames[-1]["seq"] < held["frames"][-1]["seq"]
            return http(conn, "200 OK", json.dumps({
                "events": frames,
                "next_cursor": frames[-1]["seq"] if frames else cursor,
                "has_more": more}))
    return http(conn, "404 Not Found", json.dumps({"error": "no such route"}))


def answer(conn, sub, command, attached):
    kind = command.get("cmd")
    with LOCK:
        if kind in ("fleet", "list"):
            rows = catalog_rows()
            page = command.get("page") or {}
            msg = {"type": "fleet" if kind == "fleet" else "sessions",
                   "sessions": rows, "total": len(rows)}
            send_frame(conn, {"sub": sub, "msg": msg})
            if kind == "fleet" and page.get("window") == 200:
                FEEDS.append(conn)
            return
        if kind == "attach":
            sid = command.get("session_id")
            held = SESSIONS.get(sid)
            if held is None:
                send_frame(conn, {"sub": 0, "msg": {
                    "type": "error", "message": "no such session"}})
                return
            send_frame(conn, {"sub": sub, "msg": {
                "type": "hello",
                "boundary": held["frames"][-1]["seq"] if held["frames"] else 0,
                "access": "owner",
                "capabilities": ["rename_v1", "input_idempotency",
                                 "archive_v1", "queue_item_ops_v1"],
                "state": {"title": held["title"], "running": held["running"],
                          "harness": "native", "control_modes": [],
                          "halted": False, "queue": list(held["queue"]),
                          "pending_elicitations": [],
                          "child_pending_elicitations": [],
                          "elements": [], "options": {"llm": {}},
                          "option_defaults": {"llm": {"model": "model-a"}}}}})
            return
        if kind == "page" and attached in SESSIONS:
            before = command.get("before")
            limit = int(command.get("limit", 40))
            frames = SESSIONS[attached]["frames"]
            older = [f for f in frames if before is None or f["seq"] < before]
            page = older[-limit:] if limit else []
            send_frame(conn, {"sub": sub, "msg": {
                "type": "page", "frames": page,
                "done": len(page) == len(older)}})
            return
        if kind == "create":
            CREATED[0] += 1
            sid = "background-%d" % CREATED[0]
            SESSIONS[sid] = {"title": command.get("title") or "A new thread",
                             "activity": CLOCK + 2000000, "frames": [],
                             "running": False, "queue": []}
            send_frame(conn, {"sub": sub, "msg": {
                "type": "created", "session": {"session_id": sid}}})
            for feed in list(FEEDS):
                try:
                    send_frame(feed, {"sub": 0, "msg": {
                        "type": "fleet_delta",
                        "upserts": [catalog_row(sid)], "removed": []}})
                except OSError:
                    FEEDS.remove(feed)
            return
        if kind == "input" and attached in SESSIONS:
            held = SESSIONS[attached]
            at = held["frames"][-1]["seq"] + 1 if held["frames"] else 1
            if held["running"]:
                # A running thread queues it, and the durable input is
                # the acknowledgement the queue job is waiting for.
                event = {"type": "user_input", "text": command["text"]}
                if command.get("idempotency_key"):
                    event["idempotency_key"] = command["idempotency_key"]
                fresh = [frame(at, event)]
                held["queue"].append({"input": at, "preview": command["text"],
                                      "apply": command.get("apply", "after_tool_round")})
            else:
                fresh = turn(at, command["text"], "Done, and the row says so.", 4)
                if command.get("idempotency_key"):
                    fresh[0]["event"]["idempotency_key"] = command["idempotency_key"]
            held["frames"] += fresh
            held["activity"] += 100000
            for f in fresh:
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", **f}})
            return
        if kind in ("remove_queued", "deliver_queued", "edit_queued") \
                and attached in SESSIONS:
            held = SESSIONS[attached]
            wanted = command.get("input")
            held["queue"] = [q for q in held["queue"] if q["input"] != wanted]
            echo = {"remove_queued": "queued_input_dropped",
                    "deliver_queued": "input_applied",
                    "edit_queued": "queued_input_edited"}[kind]
            at = held["frames"][-1]["seq"] + 1
            f = frame(at, {"type": echo, "input": wanted})
            held["frames"].append(f)
            send_frame(conn, {"sub": sub, "msg": {
                "type": "frame", "frame": "durable", **f}})
            return
        if kind == "interrupt" and attached in SESSIONS:
            # The bare interrupt: the run stops and what was queued
            # is what it reads, so the queue empties here.
            held = SESSIONS[attached]
            held["running"] = False
            held["queue"] = []
            return
        if kind == "models":
            send_frame(conn, {"sub": sub, "msg": {"type": "models", "harnesses": [
                {"harness": "native", "models": [
                    {"model_key": "model-a", "friendly_name": "Model A",
                     "default": True,
                     "effort": {"default": "high", "supported": ["high"]}}]}]}})
            return
        if kind == "nodes":
            send_frame(conn, {"sub": sub, "msg": {"type": "nodes", "nodes": []}})
            return
    send_frame(conn, {"sub": sub, "msg": {
        "type": "error", "message": f"unexpected {kind}"}})


# --- the app -------------------------------------------------------------

def script_for(name, out):
    if name == "queue":
        return f"""
require_thread import-queue
wait_frames 40
expect_text "Skip the archived folders."
click_ui composer_reply_input
type "a longer draft"
key SHIFT+ENTER
type "still being written"
key ALT+UP
wait_frames 30
expect_text "Editing this message"
expect_reply_draft import-queue 0 Skip the archived folders.
key CMD+A
type "Skip the archived folders, and say which ones."
key ENTER
wait_frames 60
expect_text "still being written"
screenshot {out}/queue.png
key CTRL+ENTER
wait_frames 60
expect_text "still being written"
wait_frames 10
"""
    return f"""
require_thread retry-cap
wait_frames 40
click_ui composer_reply_input
type "Ship the cap as it stands."
key CMD+ENTER
wait_frames 90
expect_open harvest-ledger
click_ui composer_reply_input
type "Credit it to the next cycle."
key CMD+ALT+ENTER
wait_frames 90
expect_open -
expect_text "Thread name (optional)"
click_ui chat_row_id_release-notes
wait_frames 60
expect_open release-notes
click_ui composer_reply_input
type "Add the quieter sidebar to the top."
key CMD+ENTER
wait_frames 90
expect_open -
expect_text "Thread name (optional)"
screenshot {out}/wrapped.png
click_ui composer_reply_input
type "Count the open invoices in the background."
key CMD+ENTER
wait_frames 120
expect_open -
expect_text "Thread name (optional)"
expect_input_text composer_reply_input ""
mouse_move 750 860
wait_frames 30
screenshot {out}/background.png
wait_frames 10
"""


def run_app(exe, home, settings, out, name, tabs):
    held = home / "Library" / "Application Support" / "hanabi"
    held.mkdir(parents=True, exist_ok=True)
    (held / "settings.json").write_text(json.dumps({
        "window_width": 1500, "window_height": 900,
        "open_tabs": tabs, "active_tab": tabs[0],
        "theme": "dark", "visual_migration": 1, "background": "off",
        "send_chords": True, "auto_name_threads": False}) + "\n")
    script = out / (name + ".e2e")
    script.write_text(script_for(name, out))
    log = out / (name + ".log")
    env = dict(os.environ)
    for knob in list(env):
        if knob.startswith(("HANABI_", "XDG_")):
            env.pop(knob)
    env.update({
        "HOME": str(home),
        "HANABI_CONFIG": str(home / "no-such-config.json"),
        "HANABI_SETTINGS_JSON": str(settings),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_BACKEND_ENDPOINT": "loopback",
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-send-chords-%d" % os.getpid(),
        "TZ": "UTC",
        "HANABI_WIN_W": "1500", "HANABI_WIN_H": "900",
    })
    with open(log, "wb") as handle:
        process = subprocess.Popen(
            [str(exe), "--e2e", str(script)], cwd=ROOT, env=env,
            stdout=handle, stderr=subprocess.STDOUT)
        try:
            code = process.wait(timeout=240)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            code = -1
    text = log.read_text(errors="replace")
    for line in text.splitlines():
        if "E2E ERROR" in line or "E2E FAIL" in line:
            print("  " + line)
    if code != 0:
        print("send chords proof: %s failed with %s; log at %s" % (name, code, log))
        print("\n".join(text.splitlines()[-40:]))
        return False
    print("  %s: pass" % name)
    return True


def inputs_on(verbs, sid):
    return [v for v in verbs if v["cmd"] == "input" and v.get("_attached") == sid]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "send-chords-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe).resolve(), Path(args.out).resolve()
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(32)
    port = listener.getsockname()[1]

    def accept():
        while True:
            try:
                conn, _ = listener.accept()
            except OSError:
                return
            threading.Thread(target=serve, args=(conn,), daemon=True).start()
    threading.Thread(target=accept, daemon=True).start()
    work = Path(tempfile.mkdtemp(prefix="hanabi-chords-proof.", dir="/tmp"))
    try:
        settings = work / "settings.json"
        settings.write_text(json.dumps({
            "default_endpoint": "loopback",
            "endpoints": [{
                "id": "loopback", "name": "Loopback", "type": "journal",
                "host": "socket.example", "mint_host": "mint.example",
                "verifier": "service:example.prod",
                "proxy_host": "127.0.0.1", "proxy_port": port}]}) + "\n")
        print("=== send chords proof: loopback journal server on %d ===" % port)

        seed_list()
        if not run_app(exe, work / "list", settings, out, "list", ["retry-cap"]):
            return 1
        with LOCK:
            verbs = list(VERBS)
            sessions = {k: {"title": v["title"],
                            "texts": [f["event"].get("text", "") for f in v["frames"]]}
                        for k, v in SESSIONS.items()}
        (out / "verbs-list.json").write_text(json.dumps(verbs, indent=1) + "\n")
        for sid, words in (("retry-cap", "Ship the cap as it stands."),
                           ("harvest-ledger", "Credit it to the next cycle."),
                           ("release-notes", "Add the quieter sidebar to the top.")):
            got = inputs_on(verbs, sid)
            if len(got) != 1 or got[0]["text"] != words:
                print("the send didn't leave as input on %s: %s" % (sid, got))
                return 1
        print("  input on each thread's own subscription: next, new, and the wrap")
        creates = [v for v in verbs if v["cmd"] == "create"]
        posts = [v for v in verbs if v["cmd"] == "_http"
                 and v["_method"] == "POST" and v["_path"].endswith("/messages")]
        if len(creates) != 1 or len(posts) != 1 \
                or "Count the open invoices" not in posts[0]["_body"] \
                or "background-1" not in posts[0]["_path"]:
            print("the background start didn't create and post: %s %s"
                  % (creates, posts))
            return 1
        if "background-1" not in sessions:
            print("the server has no thread for the background start")
            return 1
        print("  create plus the HTTP first message, and the draft stayed")

        with LOCK:
            VERBS.clear()
            FEEDS.clear()
        seed_queue()
        if not run_app(exe, work / "queue", settings, out, "queue", ["import-queue"]):
            return 1
        with LOCK:
            verbs = list(VERBS)
            queue = list(SESSIONS["import-queue"]["queue"])
        (out / "verbs-queue.json").write_text(json.dumps(verbs, indent=1) + "\n")
        removed = [v for v in verbs if v["cmd"] == "remove_queued"]
        edited = inputs_on(verbs, "import-queue")
        stops = [v for v in verbs if v["cmd"] == "interrupt"]
        if len(removed) != 1 or removed[0].get("input") != 3:
            print("Option-Up didn't take the message off the queue: %s" % removed)
            return 1
        if len(edited) != 1 or edited[0]["text"] != \
                "Skip the archived folders, and say which ones.":
            print("the edited words didn't go back as input: %s" % edited)
            return 1
        if len(stops) != 1 or "text" in stops[0] or queue:
            print("Control-Return wasn't a bare interrupt that emptied "
                  "the queue: %s %s" % (stops, queue))
            return 1
        if any("still being written" in json.dumps(v) for v in verbs
               if v["cmd"] in ("input", "_http")):
            print("the draft reached the server; it should have stayed home")
            return 1
        print("  remove_queued, the edited input, a bare interrupt, "
              "and the draft never travelled")
        print("send chords proof: pass; pictures in %s" % out)
        return 0
    finally:
        listener.close()


if __name__ == "__main__":
    raise SystemExit(main())
