#!/usr/bin/env python3
"""The welcome setup's wire proof, against a journal server this owns.

The scripted UI tests use sample data, which is exactly the backend setup
must not dress up as an agent. This runs the real app in an isolated home
pointed at a loopback journal server instead: the server mints the app's
credential, answers its catalog and its model menu, and records every
command that leaves the client. The script walks all four steps, starts a
conversation, and sends. The proof then reads its own record rather than
trusting the screen -- a create arrived, the first message arrived beside
it with the exact words, and the reply the server made is the one the
transcript drew.

No provider is configured here and nothing outside this Mac is dialled.
The server is the proof's own, its conversations are invented, and it
stops when the app does.

    python3 scripts/welcome_setup_proof.py
    python3 scripts/welcome_setup_proof.py --exe output/dev/hanabi_uitest.exe
"""

import argparse
import base64
import hashlib
import json
import os
import pathlib
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlparse

ROOT = pathlib.Path(__file__).resolve().parent.parent
NOW_MS = 1781524800000
PROMPT = "Water the orchard rows before Friday"
REPLY = "The rows are on Friday's list, drip lines first."

lock = threading.Lock()
recorded = []
created = {"id": None, "posted": False}


def note(kind, value):
    with lock:
        recorded.append((kind, value))


def catalog():
    rows = [{
        "session_id": "orchard-notes", "title": "Orchard notes",
        "title_is_human": True, "last_seq": 2,
        "last_activity_unix_ms": NOW_MS - 3600000,
        "last_event_unix_ms": NOW_MS - 3600000,
        "control_modes": [], "running": False, "hidden": False,
        "attached_nodes": [],
    }]
    with lock:
        if created["id"]:
            rows.insert(0, {
                "session_id": created["id"], "title": PROMPT,
                "title_is_human": False, "last_seq": 2,
                "last_activity_unix_ms": NOW_MS,
                "last_event_unix_ms": NOW_MS,
                "control_modes": [], "running": False, "hidden": False,
                "attached_nodes": [],
            })
    return rows


def frames_for(session):
    with lock:
        if session == created["id"] and created["posted"]:
            return [
                {"seq": 1, "created_at_unix_ms": NOW_MS,
                 "event": {"type": "user_input", "text": PROMPT}},
                {"seq": 2, "created_at_unix_ms": NOW_MS + 2000,
                 "event": {"type": "block", "run": 1, "call": 1, "index": 0,
                           "block": {"kind": "text", "text": REPLY}}},
            ]
    if session == "orchard-notes":
        return [
            {"seq": 1, "created_at_unix_ms": NOW_MS - 3600000,
             "event": {"type": "user_input", "text": "Note the grafts"}},
            {"seq": 2, "created_at_unix_ms": NOW_MS - 3598000,
             "event": {"type": "block", "run": 1, "call": 1, "index": 0,
                       "block": {"kind": "text", "text": "Noted."}}},
        ]
    return []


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
    if first & 0x0F == 8:
        raise EOFError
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
        try:
            while b"\r\n\r\n" not in request:
                chunk = conn.recv(4096)
                if not chunk:
                    return
                request += chunk
        except OSError:
            return
        head, body = request.split(b"\r\n\r\n", 1)
        lines = head.decode(errors="replace").split("\r\n")
        method, target, _ = lines[0].split(" ", 2)
        headers = {}
        for line in lines[1:]:
            if ":" in line:
                key, value = line.split(":", 1)
                headers[key.lower()] = value.strip()
        # The app reaches this server the way it reaches a real one:
        # through the endpoint's forward proxy, in absolute form, naming
        # hosts that aren't here. Nothing resolves them.
        host = ""
        if target.startswith("http://"):
            parsed = urlparse(target)
            host = parsed.hostname or ""
            target = parsed.path + ("?" + parsed.query if parsed.query else "")
        if host == "mint.example":
            note("mint", target)
            http(conn, "200 OK", "local-proof-token", "text/plain")
            return
        if "sec-websocket-key" not in headers:
            length = int(headers.get("content-length", "0"))
            if headers.get("expect") == "100-continue":
                conn.sendall(b"HTTP/1.1 100 Continue\r\n\r\n")
            while len(body) < length:
                chunk = conn.recv(min(262144, length - len(body)))
                if not chunk:
                    break
                body += chunk
            path = urlparse(target).path
            if method == "POST" and path.endswith("/messages"):
                payload = json.loads(body[:length].decode() or "{}")
                note("messages", {"path": path, "body": payload})
                with lock:
                    created["posted"] = True
                http(conn, "202 Accepted", json.dumps({"input_ids": [1]}))
                return
            note("http", {"method": method, "path": path})
            if path.endswith("/events"):
                http(conn, "200 OK", json.dumps(
                    {"events": [], "next_cursor": 0, "has_more": False}))
            else:
                http(conn, "200 OK", "{}")
            return

        accept = base64.b64encode(hashlib.sha1(
            (headers["sec-websocket-key"]
             + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        conn.sendall((
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\nConnection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n").encode())
        sessions = {}
        while True:
            try:
                envelope = read_frame(conn)
            except (EOFError, OSError, ValueError):
                return
            sub = envelope.get("sub", 0)
            command = envelope.get("payload", {})
            kind = command.get("cmd")
            note("cmd", command)
            if kind in ("fleet", "list"):
                rows = catalog()
                msg = {"type": "fleet" if kind == "fleet" else "sessions",
                       "sessions": rows, "total": len(rows)}
            elif kind == "models":
                msg = {"type": "models", "harnesses": [{
                    "harness": "native", "offered": True, "automatic": True,
                    "models": [
                        {"model_key": "orchard-spark",
                         "friendly_name": "Orchard Spark", "default": True,
                         "effort": {"default": "high",
                                    "supported": ["low", "high"]}},
                        {"model_key": "orchard-deep",
                         "friendly_name": "Orchard Deep", "default": False,
                         "effort": {"default": "high",
                                    "supported": ["high", "max"]}},
                    ]}]}
            elif kind == "nodes":
                msg = {"type": "nodes", "nodes": []}
            elif kind == "create":
                with lock:
                    created["id"] = "orchard-watering"
                msg = {"type": "created",
                       "session": {"session_id": "orchard-watering"}}
            elif kind == "attach":
                session = command.get("session_id")
                sessions[sub] = session
                frames = frames_for(session)
                msg = {"type": "hello", "access": "owner",
                       "boundary": max([f["seq"] for f in frames], default=0),
                       "capabilities": [],
                       "state": {
                           "title": PROMPT if session == "orchard-watering"
                                    else "Orchard notes",
                           "running": False, "control_modes": [],
                           "harness": "native", "queue": [],
                           "pending_elicitations": [],
                           "child_pending_elicitations": [], "elements": []}}
            elif kind == "page":
                msg = {"type": "page",
                       "frames": frames_for(sessions.get(sub)), "done": True}
            elif kind == "input":
                continue
            else:
                msg = {"type": "error", "message": f"unexpected {kind}"}
            try:
                send_frame(conn, {"sub": sub, "msg": msg})
            except OSError:
                return


SCRIPT = f"""
wait_wall 3
expect_text_drawn "Welcome to Hanabi" within=600
expect_text "Studio answered, and its conversations are loaded."
expect_text "2 models available"
expect_text "default: Orchard Spark"
assert_ui welcome_start_without_agent hidden=false
click_ui welcome_check_again
wait_wall 2
expect_text "2 models available"
click_ui welcome_next
wait_frames 10
expect_text "Step 2 of 4"
click_ui welcome_notify_waiting_toggle
wait_frames 6
click_ui welcome_next
wait_frames 10
expect_text "Step 3 of 4"
click_ui welcome_capture_toggle
wait_frames 6
click_ui welcome_next
wait_frames 10
expect_text "Step 4 of 4"
expect_text "Studio answered, and its conversations are loaded."
assert_ui welcome_start_without_agent hidden=false
click_ui welcome_finish
wait_frames 20
expect_no_ui welcome_card
click_ui composer_reply_input
type "{PROMPT}"
key ENTER
wait_wall 4
expect_text_drawn "{PROMPT}" within=600
expect_text_drawn "{REPLY}" within=600
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=str(ROOT / "output/hanabi_uitest.exe"))
    args = parser.parse_args()

    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(32)
    listener.settimeout(0.2)
    port = listener.getsockname()[1]
    stopping = threading.Event()

    def accept():
        while not stopping.is_set():
            try:
                conn, _ = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            threading.Thread(target=serve, args=(conn,), daemon=True).start()

    threading.Thread(target=accept, daemon=True).start()
    try:
        with tempfile.TemporaryDirectory(prefix="hanabi-welcome-proof.") as tmp:
            home = pathlib.Path(tmp)
            # No settings file at all: a home nobody has run the app in.
            (home / "Library/Application Support/hanabi").mkdir(parents=True)
            endpoints = home / "endpoints.json"
            endpoints.write_text(json.dumps({
                "default_endpoint": "studio",
                "endpoints": [{
                    "id": "studio", "name": "Studio", "type": "journal",
                    "host": "socket.example", "mint_host": "mint.example",
                    "verifier": "service:example.prod", "app_id": "424242",
                    "proxy_host": "127.0.0.1", "proxy_port": port}]}))
            script = home / "welcome.e2e"
            script.write_text(SCRIPT)
            env = {k: v for k, v in os.environ.items()
                   if not k.startswith(("HANABI_", "XDG_"))}
            env.update(
                HOME=str(home),
                HANABI_CONFIG=str(home / "no-such-config.json"),
                HANABI_SETTINGS_JSON=str(endpoints),
                HANABI_CACHE_DIR=str(home / "cache"),
                HANABI_TOKEN_FILE=str(home / "token.json"),
                HANABI_TEST_PERMISSIONS="allowed",
                HANABI_PASTEBOARD_NAME=f"hanabi-welcome-proof-{os.getpid()}",
                TZ="UTC")
            done = subprocess.run(
                [args.exe, "--e2e", str(script)], cwd=ROOT, env=env,
                capture_output=True, text=True, timeout=120)
            if done.returncode != 0:
                sys.stdout.write(done.stdout[-6000:])
                sys.stderr.write(done.stderr[-6000:])
                print("recorded:", json.dumps(recorded, indent=1)[:4000])
                return 1
            saved = json.loads((home /
                "Library/Application Support/hanabi/settings.json").read_text())
    finally:
        stopping.set()
        listener.close()

    commands = [v for k, v in recorded if k == "cmd"]
    kinds = [c.get("cmd") for c in commands]
    posts = [v for k, v in recorded if k == "messages"]
    checks = {
        "the catalog was read": any(k in ("fleet", "list") for k in kinds),
        "the model menu was asked, then asked again":
            kinds.count("models") >= 2,
        "one create arrived": kinds.count("create") == 1,
        "the create named no sample thread":
            all("t1" not in json.dumps(c) for c in commands
                if c.get("cmd") == "create"),
        "the first message arrived beside it":
            len(posts) == 1
            and posts[0]["path"] == "/sessions/orchard-watering/messages",
        "the message carries the exact words":
            bool(posts) and posts[0]["body"].get("messages", [{}])[0]
            .get("text") == PROMPT,
        "setup finished and reset its step":
            saved.get("seen_welcome") is True
            and saved.get("welcome_setup_step") == 0,
        "the choices saved": saved.get("notify_waiting") is True
            and saved.get("capture_hotkey") is True,
    }
    for name, ok in checks.items():
        print(f"{'ok  ' if ok else 'FAIL'}  {name}")
    if not all(checks.values()):
        print("commands:", kinds)
        print("posts:", json.dumps(posts))
        print("saved:", {k: saved.get(k) for k in
                         ("seen_welcome", "welcome_setup_step",
                          "notify_waiting", "capture_hotkey")})
        return 1
    print("welcome setup proof: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
