#!/usr/bin/env python3
"""Side chats, end to end, against the journal wire on loopback.

The in-process mock can't prove a fork, because a fork is a server
verb. This script owns a loopback server instead: it mints the
credential, answers the catalog and its feed, attaches, pages, and
records every verb the client actually sends, all in the shapes
docs/SERVER_API.md documents. The app then asks a question with
/side, and the server lists the child in the catalog and pushes it as
a delta -- hiding it is the client's job, and a server that politely
left it out would prove nothing about the client.

The scripted app here is headless on purpose. A windowed scripted run
refuses every backend but the offline mock, because real input into a
real window must not be able to reach a real backend, and this script
isn't going to weaken that guard for a picture. The same flow runs in
a real window against the mock (tests/ui/
a_side_chat_brings_its_answer_back.e2e, windowed); this run is the one
that proves what left the client.

What the run asserts, between the app and this script:

1. `fork_with_prompt` left the client with the parent's id and the
   question, after an attach that checked the source's capabilities.
2. The child opened beside its parent, the sidebar has no row for it
   after both catalog doors named it, and the parent carries a chip.
3. A follow-up in the child went out as `input` on an attached
   subscription, and Add to chat quoted that newest answer into the
   parent's draft without the server hearing anything about it.
4. A second process on the same home finds the child still hidden and
   still reachable from its parent, because the filing record on disk
   holds ids and nothing the reader wrote.

What this can't prove, and doesn't claim: a configured backend's own
fork -- how it copies context, what it does with a running source,
whether its catalog calls the child a root or a child. The child here
is a root with fork provenance, which is what the contract documents,
and the client sets aside child rows the same way.

    export PATH="$HOME/zig016/zig-aarch64-macos-0.16.0:$PATH"
    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 2 /usr/bin/python3 scripts/side_chats_proof.py \
        --exe output/dev/hanabi_uitest.exe

`--before` drives /btw instead, for photographing a build that has no
side chats: the same question, the same server, a visible fork that
takes the parent's place. Pictures and logs land in
output/side-chats-proof/.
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
QUESTION = "Would a smaller cap break the queue?"
FOLLOWUP = "And at two, with the numbers?"
FIRST_ANSWER = (
    "No. The queue drains inside one cap, so a smaller cap only "
    "changes how often the sender waits, not whether work piles up."
)
SECOND_ANSWER = (
    "Two still drains: 12 queued at the peak against a drain of 40 "
    "a second, and the worst wait falls from 450 ms to 300 ms."
)

LOCK = threading.Lock()
VERBS = []          # every command the client sent, auth stripped
FEEDS = []          # held catalog-feed connections, for delta pushes
SESSIONS = {}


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


def seed():
    SESSIONS.clear()
    SESSIONS["retry-cap"] = {
        "title": "Fix the retry cap",
        "activity": CLOCK + 900000,
        "frames": (
            turn(1, "The sender keeps retrying past the point where the "
                    "queue has already moved on. Cap it at three?",
                 "Capped at three. The sender gives up after the third "
                 "attempt and says so in the row instead of spinning, "
                 "and the queue keeps the message for a later drain.", 1)
            + turn(4, "Does anything read the old unlimited path?",
                   "Nothing does. Two call sites passed a cap already, "
                   "and the third was the one you just had me fix.", 2)),
    }
    for sid, title, at, q, a in (
            ("harvest-ledger", "Reconcile the harvest ledger", 600000,
             "Why is the orchard total short by twelve crates?",
             "A late credit landed after the cycle closed."),
            ("release-notes", "Draft the release notes", 300000,
             "What shipped this week?",
             "Three fixes and the quieter sidebar."),
            ("queue-audit", "Audit the send queue", 100000,
             "Can a queued message outlive its thread?",
             "It can't. Closing the thread files it with a notice.")):
        SESSIONS[sid] = {"title": title, "activity": CLOCK + at,
                         "frames": turn(1, q, a, 1)}


def catalog_row(sid):
    held = SESSIONS[sid]
    row = {"session_id": sid, "title": held["title"], "title_is_human": True,
           "last_seq": held["frames"][-1]["seq"], "running": False,
           "control_modes": [], "hidden": False, "resolved_status": {"kind": "idle"},
           "last_activity_unix_ms": held["activity"],
           "last_event_unix_ms": held["activity"],
           "last_run_complete_unix_ms": held["activity"]}
    if held.get("forked_from"):
        row["forked_from"] = {"session_id": held["forked_from"]}
    return row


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
            # The feed's opening ask closes its window at 200 and then
            # holds the connection for pushes. Keep it, so a fork can
            # arrive the way a real one does.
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
                "type": "hello", "boundary": held["frames"][-1]["seq"],
                "access": "owner",
                "capabilities": ["fork_with_prompt_v1", "rename_v1",
                                 "input_idempotency", "archive_v1"],
                "state": {"title": held["title"], "running": False,
                          "harness": "native", "control_modes": [],
                          "halted": False, "queue": [],
                          "pending_elicitations": [],
                          "child_pending_elicitations": [],
                          "elements": [], "options": {"llm": {}},
                          "option_defaults": {"llm": {"model": "model-a"}}}}})
            return
        if kind == "page" and attached in SESSIONS:
            before = command.get("before")
            limit = int(command.get("limit", 40))
            frames = SESSIONS[attached]["frames"]
            older = [f for f in frames
                     if before is None or f["seq"] < before]
            page = older[-limit:] if limit else []
            send_frame(conn, {"sub": sub, "msg": {
                "type": "page", "frames": page,
                "done": len(page) == len(older)}})
            return
        if kind in ("fork_with_prompt", "fork"):
            source = SESSIONS[command["source_session_id"]]
            child = "retry-cap-side"
            copied = [frame(1, {"type": "fork_boundary"})]
            copied += [frame(f["seq"] + 1, f["event"])
                       for f in source["frames"]]
            if kind == "fork_with_prompt":
                at = copied[-1]["seq"] + 1
                copied += turn(at, command["prompt"], FIRST_ANSWER, 3)
            SESSIONS[child] = {
                "title": command.get("title") or source["title"],
                "activity": CLOCK + 1200000, "frames": copied,
                "forked_from": command["source_session_id"]}
            send_frame(conn, {"sub": sub, "msg": {
                "type": "created", "session": {"session_id": child}}})
            # And the delta a real catalog would push for it.
            for feed in list(FEEDS):
                try:
                    send_frame(feed, {"sub": 0, "msg": {
                        "type": "fleet_delta",
                        "upserts": [catalog_row(child)], "removed": []}})
                except OSError:
                    FEEDS.remove(feed)
            return
        if kind == "input" and attached in SESSIONS:
            held = SESSIONS[attached]
            at = held["frames"][-1]["seq"] + 1
            fresh = turn(at, command["text"], SECOND_ANSWER, 4)
            if command.get("idempotency_key"):
                fresh[0]["event"]["idempotency_key"] = \
                    command["idempotency_key"]
            held["frames"] += fresh
            held["activity"] += 100000
            # No acknowledgement in this protocol: the durable input is
            # the acknowledgement, and the reply follows it.
            for f in fresh:
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", **f}})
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

def script_for(name, out, before):
    if before:
        return f"""
require_thread retry-cap
wait_frames 30
click_ui composer_reply_input
type "/btw {QUESTION}"
key ENTER
wait_frames 90
require_thread retry-cap-side
expect_text "No. The queue drains inside one cap"
assert_ui chat_row_id_retry-cap-side hidden=false
mouse_move 750 860
wait_frames 30
screenshot {out}/before_btw_fork.png
wait_frames 10
"""
    if name == "second":
        return f"""
require_thread retry-cap
wait_frames 60
expect_no_ui chat_row_id_retry-cap-side
assert_ui side_chat_open_retry-cap-side hidden=false
click_ui side_chat_open_retry-cap-side
wait_frames 60
require_thread retry-cap-side
expect_layout "tabs(group(row(tabs(retry-cap),tabs(retry-cap-side))))"
expect_text "Two still drains"
expect_no_ui chat_row_id_retry-cap-side
mouse_move 750 860
wait_frames 20
"""
    return f"""
require_thread retry-cap
wait_frames 30
click_ui composer_reply_input
type "/side {QUESTION}"
key ENTER
wait_frames 90
require_thread retry-cap-side
expect_layout "tabs(group(row(tabs(retry-cap),tabs(retry-cap-side))))"
expect_pane_identity
expect_text "No. The queue drains inside one cap"
assert_ui side_chat_label hidden=false
expect_no_ui chat_row_id_retry-cap-side
assert_ui chat_row_id_retry-cap hidden=false
assert_ui side_chat_open_retry-cap-side hidden=false
mouse_move 750 860
wait_frames 30
screenshot {out}/after_side_chat.png
wait_frames 10
click_ui composer_reply_input
type "{FOLLOWUP}"
key ENTER
expect_text_drawn "Two still drains" within=540
wait_frames 60
click_ui composer_reply_input_other
wait_frames 10
type "Ship it at two, then:"
wait_frames 10
click_ui side_chat_add
wait_frames 20
expect_draft_contains Ship it at two, then:
expect_draft_contains > Side chat
expect_draft_contains {FOLLOWUP}
expect_draft_contains > Two still drains
expect_no_ui chat_row_id_retry-cap-side
mouse_move 750 860
wait_frames 30
screenshot {out}/after_add_to_chat.png
wait_frames 10
"""


def run_app(exe, home, settings, out, name, before=False):
    script = out / (name + ".e2e")
    script.write_text(script_for(name, out, before))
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
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-side-chats-%d" % os.getpid(),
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
        print("side chats proof: %s failed with %s; log at %s"
              % (name, code, log))
        print("\n".join(text.splitlines()[-40:]))
        return False
    print("  %s: pass" % name)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "side-chats-proof"))
    parser.add_argument("--before", action="store_true",
                        help="drive /btw, for a build with no side chats")
    args = parser.parse_args()
    exe, out = Path(args.exe).resolve(), Path(args.out).resolve()
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    seed()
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
    work = Path(tempfile.mkdtemp(prefix="hanabi-side-proof.", dir="/tmp"))
    try:
        home = work / "home"
        held = home / "Library" / "Application Support" / "hanabi"
        held.mkdir(parents=True)
        (held / "settings.json").write_text(json.dumps({
            "window_width": 1500, "window_height": 900,
            "open_tabs": ["retry-cap"], "active_tab": "retry-cap",
            "theme": "dark", "visual_migration": 1,
            "background": "off"}) + "\n")
        settings = work / "settings.json"
        settings.write_text(json.dumps({
            "default_endpoint": "loopback",
            "endpoints": [{
                "id": "loopback", "name": "Loopback", "type": "journal",
                "host": "socket.example", "mint_host": "mint.example",
                "verifier": "service:example.prod",
                "proxy_host": "127.0.0.1", "proxy_port": port}]}) + "\n")
        print("=== side chats proof: loopback journal server on %d ===" % port)
        name = "before" if args.before else "first"
        if not run_app(exe, home, settings, out, name, args.before):
            return 1
        with LOCK:
            verbs = list(VERBS)
        (out / "verbs.json").write_text(json.dumps(verbs, indent=1) + "\n")
        forks = [v for v in verbs if v["cmd"] == "fork_with_prompt"]
        if len(forks) != 1 or forks[0]["source_session_id"] != "retry-cap" \
                or forks[0]["prompt"] != QUESTION or forks[0]["_sub"] != 0 \
                or not forks[0]["_auth"]:
            print("the fork didn't leave the client as documented: %s" % forks)
            return 1
        at = verbs.index(forks[0])
        if not any(v["cmd"] == "attach" and v.get("session_id") == "retry-cap"
                   for v in verbs[:at]):
            print("the client forked without checking the source first")
            return 1
        print("  fork_with_prompt on the control channel, question and all")
        if args.before:
            print("  before picture in %s" % out)
            return 0
        inputs = [v for v in verbs if v["cmd"] == "input"]
        if len(inputs) != 1 or inputs[0]["text"] != FOLLOWUP \
                or inputs[0]["_sub"] != 1 \
                or inputs[0]["_attached"] != "retry-cap-side":
            print("the follow-up didn't leave as input on the child: %s" % inputs)
            return 1
        if any("Side chat" in json.dumps(v) for v in verbs
               if v["cmd"] in ("input", "_http")):
            print("Add to chat sent something; it should only write a draft")
            return 1
        print("  input on the child's subscription; the quote sent nothing")
        records = list((home / "cache").rglob("side_chats.json"))
        if len(records) != 1:
            print("expected one filing record, found %s" % records)
            return 1
        text = records[0].read_text()
        if "retry-cap-side" not in text or "smaller cap" in text:
            print("the filing record holds more or less than ids: %s" % text)
            return 1
        print("  the record on disk holds ids and none of the words")
        # The same home again, with nothing reseeded. The child is still
        # in the catalog this server serves, so still hidden can only
        # mean the record did its job before the first list landed.
        if not run_app(exe, home, settings, out, "second"):
            return 1
        print("  relaunched: still hidden, still reachable from its parent")
        print("side chats proof: pass; pictures in %s" % out)
        return 0
    finally:
        listener.close()


if __name__ == "__main__":
    raise SystemExit(main())
