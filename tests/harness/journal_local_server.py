#!/usr/bin/env python3
import argparse
import base64
import hashlib
import json
import os
import threading
import time
import traceback

_served_lock = threading.Lock()
_served_threads = []
_thread_errors = []
_other_errors = []


class ProtocolError(AssertionError):
    pass


def require(condition, detail):
    if not condition:
        raise ProtocolError(detail)


def _record_thread_error(args):
    text = "".join(traceback.format_exception(
        args.exc_type, args.exc_value, args.exc_traceback))
    if issubclass(args.exc_type, ProtocolError):
        _thread_errors.append(text)
    else:
        _other_errors.append(text)


threading.excepthook = _record_thread_error


session_of_sub = {}

# How many times each session has been ATTACHED to. A child probe is one
# attach on its own connection, so this is the only place a test can see
# whether the client probed a child at all -- the client's own state says what
# it believes, not what it did on the wire.
_probe_lock = threading.Lock()
attach_counts = {}
# Every page command aimed at resume-local, so a test can say how much a
# resume asked the wire for. resume-local is 100 durable user_input frames,
# seq 1..100, paged newest-first the way the real server pages.
page_requests = []
RESUME_TOP = 100
# The catalog, paged two rows at a time whatever limit the client asks for,
# the way a server that caps its pages does. The first row's title is
# mutable so a test can watch a head walk notice exactly one change.
fleet_title = ["source"]
fleet_asks = []
list_asks = []
live_attaches = [0]
# One goal, held the way a server holds it: the attach reports it, slash
# text arriving as ordinary input moves it, and a durable goal_updated
# past the boundary is the only answer. The harness records every input
# it was sent, so the test reads what left the client rather than what
# the client believes it sent. This fixture speaks the documented wire;
# it proves nothing about a real server's ingress.
goal_held = {"objective": "Ship a harvest batch that matches the ledger",
             "done_when": "Every account reconciles", "phase": "active",
             "revision": 2}
goal_inputs = []
goal_seq = [10]
halt_commands = []


_scale_rows = None


def scale_rows():
    """The measured account, scrubbed to counts: 499 roots active in a day,
    2,900 archived roots, and one parent with 2,008 children. Rows carry the
    fields the decoder reads at roughly real widths; no real title or id is
    involved. The ~1,100 pin-overlay entries aren't catalog rows, so this
    wire fixture doesn't pretend to include them."""
    global _scale_rows
    if _scale_rows is not None:
        _scale_rows[0]["title"] = fleet_title[0]
        return _scale_rows
    rows = []
    clock = 1700000000000
    for i in range(499):
        rows.append({
            "session_id": f"active-{i:04d}-0000-4000-8000-000000000000",
            "title": fleet_title[0] if i == 0 else f"active conversation {i} with a title of ordinary length",
            "title_is_human": i % 3 == 0, "last_seq": 1000 + i,
            "last_activity_unix_ms": clock - i * 1000,
            "last_event_unix_ms": clock - i * 1000,
            "last_run_complete_unix_ms": clock - i * 1000 - 500,
            "control_modes": [], "running": i < 12, "hidden": False,
            "workspace": "/work/example/project", "origin_application": "web",
            "attached_nodes": ["linux-example"] if i % 4 == 0 else [],
            "status": {"subject": f"subject {i}", "headline": "working through the next bounded step"},
            "tree": {"root": f"active-{i:04d}-0000-4000-8000-000000000000",
                     "working_descendants": 8 if i == 0 else 0,
                     "tree_working": 9 if i == 0 else 1,
                     "descendants": {"parked": 2 if i == 0 else 0}},
        })
    parent = rows[0]["session_id"]
    for i in range(2008):
        rows.append({
            "session_id": f"child-{i:04d}-0000-4000-8000-000000000000",
            "parent": parent, "title": f"bounded child job {i}",
            "last_seq": 200 + i % 800,
            "last_activity_unix_ms": clock - 500000 - i * 1000,
            "last_event_unix_ms": clock - 500000 - i * 1000,
            "control_modes": [], "running": i < 8,
            "workspace": "/work/example/project", "attached_nodes": [],
            "status": {"subject": "child job", "headline": "reported its bounded result"},
        })
    for i in range(2900):
        at = clock - 30000000 - i * 60000
        rows.append({
            "session_id": f"archived-{i:04d}-0000-4000-8000-000000000000",
            "title": f"archived conversation {i} with a title of ordinary length",
            "last_seq": 100 + i % 900, "last_activity_unix_ms": at,
            "last_event_unix_ms": at, "archived_at_unix_ms": at + 1000,
            "control_modes": [], "running": False,
            "workspace": "/work/example/project", "attached_nodes": [],
            "status": {"subject": f"old subject {i}", "headline": "finished and filed"},
        })
    _scale_rows = rows
    return rows


def fleet_rows():
    if os.environ.get("HANABI_LOCAL_CATALOG") == "real":
        return scale_rows()
    return [
        {"session_id": "source-local", "title": fleet_title[0], "last_seq": 2,
         "last_activity_unix_ms": 1700000003000,
         "control_modes": [],
         "tree": {"root": "source-local", "working_descendants": 1,
                  "tree_working": 2, "descendants": {"parked": 1}}},
        {"session_id": "child-local", "parent": "source-local", "last_seq": 1,
         "running": True, "last_activity_unix_ms": 1700000002000,
         "control_modes": []},
        {"session_id": "quiet-local", "title": "acme session",
         "title_is_human": False, "origin_application": "acme",
         "status": {"subject": "quiet"}, "last_seq": 5,
         "last_activity_unix_ms": 1700000001000, "control_modes": []},
        {"session_id": "old-local", "title": "old", "last_seq": 4,
         "last_activity_unix_ms": 1700000000000, "control_modes": []},
    ]


def catalog_page(command, kind):
    page = command.get("page")
    require(isinstance(page, dict), command)
    require(page.get("limit") in (200, 5000), page)
    cursor = page.get("cursor")
    if cursor is None:
        if kind == "fleet":
            require(page.get("window") == page.get("limit"), page)
        start = 0
    else:
        require("window" not in page, page)
        start = int(cursor["after"])
    rows = fleet_rows()
    page_size = 500 if os.environ.get("HANABI_LOCAL_CATALOG") == "real" else 2
    chunk = rows[start:start + page_size]
    msg = {"type": "fleet" if kind == "fleet" else "sessions",
           "sessions": chunk, "total": len(rows)}
    if start + page_size < len(rows):
        msg["cursor"] = {"after": start + page_size}
    return msg


def wired_frames():
    """One conversation in a deployment's own spellings, which the test's
    endpoint maps back: author ids, an element's registry key under both
    names, and a container namespace. The socket pages these and the
    events route serves them again, because the two doors carrying the
    same frames is exactly what a translator on only one of them misses."""
    return [
        {"seq": 1, "created_at_unix_ms": 1700000000000,
         "event": {"type": "user_input", "text": "wired question",
                   "author_uid": "1001",
                   "author": {"uid": "1001", "name": "Ana Lopez"}}},
        {"seq": 2, "created_at_unix_ms": 1700000002000,
         "event": {"type": "block", "run": 1, "call": 1, "index": 0,
                   "block": {"kind": "text", "text": "wired answer"}}},
        {"seq": 3, "created_at_unix_ms": 1700000003000,
         "event": {"type": "element_emitted", "element": {
             "instance": "diff-card", "revision": 1, "placement": "inline",
             "element": "acme/Diff", "projection": "Diff D101", "run": 1,
             "tree": {"t": "acme/Diff", "p": {"id": "D101", "login": "ana"},
                      "o": "Diff D101"}}}},
        {"seq": 4, "created_at_unix_ms": 1700000004000,
         "event": {"type": "user_input", "text": "queued wired follow-up"}},
    ]


def resume_page(command):
    before = command.get("before")
    limit = int(command.get("limit", 40))
    hi = RESUME_TOP if before is None else min(int(before) - 1, RESUME_TOP)
    lo = max(1, hi - limit + 1)
    frames = [{"seq": n, "created_at_unix_ms": 1700000000000 + n * 1000,
               "event": {"type": "user_input", "text": f"row {n}"}}
              for n in range(lo, hi + 1)] if hi >= 1 else []
    return {"type": "page", "frames": frames, "done": lo <= 1}
attachment_received = threading.Event()
big_received = threading.Event()
attachment_payload = None
posted_targets = set()
# The app id each transport presented, by route family. The dial carries it
# in its query and HTTP in a header; _report requires one identical value
# across every family, because the allowlist is per operation and a value
# that drifted between transports is exactly a route that works beside a
# route that refuses.
_app_id_lock = threading.Lock()
app_ids_seen = {}


def note_app_id(family, value, count=1):
    require(value, f"{family} presented no app id")
    require(count == 1, f"{family} presented the app id {count} times")
    with _app_id_lock:
        app_ids_seen.setdefault(family, set()).add(value)

redirect_target_port = None
redirect_target_requests = []
redirect_source_posts = []
_redirect_lock = threading.Lock()


_redirect_target_stop = threading.Event()


def _count_redirect_target(listener):
    listener.settimeout(0.2)
    while not _redirect_target_stop.is_set():
        try:
            conn, _ = listener.accept()
        except socket.timeout:
            continue
        except OSError:
            return
        with conn:
            request = b""
            try:
                conn.settimeout(2)
                while b"\r\n\r\n" not in request:
                    chunk = conn.recv(4096)
                    if not chunk:
                        break
                    request += chunk
            except (socket.timeout, OSError):
                pass
            line = request.split(b"\r\n", 1)[0].decode(errors="replace")
            with _redirect_lock:
                redirect_target_requests.append(line)
            body = b'{"input_ids":[777]}'
            try:
                conn.sendall(
                    b"HTTP/1.1 202 Accepted\r\n"
                    + b"Content-Type: application/json\r\n"
                    + f"Content-Length: {len(body)}\r\n".encode()
                    + b"Connection: close\r\n\r\n"
                    + body)
            except OSError:
                pass


def start_redirect_target():
    global redirect_target_port
    target = socket.socket()
    target.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    target.bind(("127.0.0.1", 0))
    target.listen(4)
    redirect_target_port = target.getsockname()[1]
    thread = threading.Thread(target=_count_redirect_target, args=(target,), daemon=True)
    thread.start()
    return target, thread


def _dumps(v):
    return json.dumps(v, separators=(",", ":"))
import signal
import socket
import struct
import sys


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


def serve_connection(listener):
    try:
        conn, _ = listener.accept()
    except socket.timeout:
        return False
    thread = threading.Thread(target=_serve, args=(conn,), daemon=True)
    thread.start()
    with _served_lock:
        _served_threads.append(thread)
    return True


def _serve(conn):
    with conn:
        request = b""
        while b"\r\n\r\n" not in request:
            request += conn.recv(4096)
        head, body = request.split(b"\r\n\r\n", 1)
        lines = head.decode().split("\r\n")
        method, target, _ = lines[0].split(" ", 2)
        # This server is also the settings endpoint's forward proxy, so the
        # client's requests arrive in absolute form for a host that isn't
        # here. The harness's own probes still dial it directly.
        proxied = target.startswith("http://")
        if proxied:
            from urllib.parse import urlparse
            parsed_target = urlparse(target)
            require(parsed_target.hostname in ("socket.example", "web.example"),
                    target)
            target = parsed_target.path + (
                "?" + parsed_target.query if parsed_target.query else "")
        headers = {}
        header_counts = {}
        for line in lines[1:]:
            if ":" in line:
                key, value = line.split(":", 1)
                headers[key.lower()] = value.strip()
                header_counts[key.lower()] = header_counts.get(key.lower(), 0) + 1

        def presented(family):
            require(proxied, f"{family} bypassed the settings endpoint's proxy")
            note_app_id(family, headers.get("x-hanabi-app-id"),
                        header_counts.get("x-hanabi-app-id", 0))

        if method == "GET" and target.startswith("/sessions/"):
            require(headers.get("x-hanabi-credential") == "local-test-token", headers)
            presented("events")
            from urllib.parse import urlparse, parse_qs
            parsed = urlparse(target)
            require(parsed.path in ("/sessions/quiet-local/events",
                                    "/sessions/wired-local/events"), target)
            query = parse_qs(parsed.query)
            require(set(query) == {"cursor", "limit"}, query)
            cursor = int(query["cursor"][0])
            limit = int(query["limit"][0])
            require(1 <= limit <= 500, limit)
            if parsed.path == "/sessions/wired-local/events":
                events = [{"seq": f["seq"],
                           "created_at_unix_ms": f["created_at_unix_ms"],
                           "event": f["event"]} for f in wired_frames()]
                body = json.dumps({"events": events, "next_cursor": 4,
                                   "has_more": False},
                                  separators=(",", ":")).encode()
                conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                             + f"Content-Length: {len(body)}\r\n".encode()
                             + b"Connection: close\r\n\r\n" + body)
                return
            events = []
            for seq in (10, 20, 30, 40, 50):
                if seq <= cursor:
                    continue
                events.append({"seq": seq,
                               "created_at_unix_ms": 1700000000000 + seq,
                               "event": {"type": "user_input",
                                         "text": f"journal row {seq}"}
                               if seq % 20 else
                               {"type": "block",
                                "block": {"kind": "text",
                                          "text": f"answer {seq}"}}})
                if len(events) == 2:
                    break
            body = json.dumps({
                "events": events,
                "next_cursor": events[-1]["seq"] if events else cursor,
                "has_more": bool(events) and events[-1]["seq"] < 50,
            }, separators=(",", ":")).encode()
            conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                         + f"Content-Length: {len(body)}\r\n".encode()
                         + b"Connection: close\r\n\r\n" + body)
            return
        if target.startswith("/artifacts/") or target.startswith("/api/"):
            # Every other HTTP call site: the artifact read on the socket
            # host, and the web companion's inbox, GraphQL, generic, image
            # and pin routes. Each answers the smallest shape its caller
            # accepts; what this checks is the identity on the way in.
            length = int(headers.get("content-length", "0"))
            while len(body) < length:
                body += conn.recv(length - len(body))
            family = {
                "/api/inbox/state": "inbox-" + method.lower(),
                "/api/graphql": "graphql",
                "/api/session-overlay": "pin",
            }.get(target)
            if family is None:
                family = ("artifacts" if target.startswith("/artifacts/")
                          else "web-image" if target.startswith("/api/attachments/")
                          else "web-call")
            presented(family)
            if family == "artifacts":
                require(headers.get("x-hanabi-credential") == "local-test-token", headers)
                payload, kind = b"artifact-bytes", "text/plain"
            elif family == "web-image":
                payload, kind = b"png-bytes", "image/png"
            elif family == "graphql":
                payload = b'{"success":true,"result":{"data":{}}}'
                kind = "application/json"
            elif target == "/api/elements/query":
                # The broker asks in the deployment's id and answers with
                # its handle spelling.
                asked = json.loads(body[:length].decode())
                require(asked.get("queryId") == "acme.diff", asked)
                payload = b'{"result":{"login":"ana","title":"card"}}'
                kind = "application/json"
            elif family.startswith("inbox"):
                payload, kind = b'{"read":[]}', "application/json"
            else:
                payload, kind = b"{}", "application/json"
            conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: " + kind.encode()
                         + b"\r\nContent-Length: "
                         + f"{len(payload)}\r\n".encode()
                         + b"Connection: close\r\n\r\n" + payload)
            return
        if method == "POST":
            global attachment_payload
            # Before the shapes split, so the large early-refusal, reset
            # and accepted uploads are checked exactly as the small ones are.
            presented("messages")
            length = int(headers.get("content-length", "0"))
            # The three shapes a large body actually meets. The real route
            # judges the request before it reads one, so a refusal can be
            # a complete response sent while the body is still the
            # client's problem -- and authentication is network work, so
            # it can arrive well after a one-second Expect wait gives up.
            # A reset mid-body is the other half: no response at all, and
            # a write that must come back as an error rather than a signal.
            if target in ("/sessions/early-reject-local/messages",
                          "/sessions/close-local/messages",
                          "/sessions/big-local/messages"):
                require(headers.get("expect") == "100-continue", headers)
                require(headers.get("x-hanabi-credential") == "local-test-token", headers)
                require(length > 1000000, length)
                if target == "/sessions/early-reject-local/messages":
                    time.sleep(1.6)
                    response = b'{"error":"the credential was refused"}'
                    conn.sendall(
                        b"HTTP/1.1 403 Forbidden\r\n"
                        + b"Content-Type: application/json\r\n"
                        + f"Content-Length: {len(response)}\r\n".encode()
                        + b"Connection: close\r\n\r\n" + response)
                    return
                conn.sendall(b"HTTP/1.1 100 Continue\r\n\r\n")
                if target == "/sessions/close-local/messages":
                    conn.recv(32768)
                    time.sleep(0.3)
                    conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                                    struct.pack("ii", 1, 0))
                    return
                while len(body) < length:
                    body += conn.recv(min(262144, length - len(body)))
                payload = json.loads(body[:length].decode())
                files = payload["messages"][0]["attachments"]
                require([f["name"] for f in files] == ["big.md"], files)
                require(len(base64.b64decode(files[0]["data"])) == 3000000,
                        len(files[0]["data"]))
                # Chunked, because a proxy may hand the answer back that way.
                conn.sendall(
                    b"HTTP/1.1 202 Accepted\r\n"
                    b"Content-Type: application/json\r\n"
                    b"Transfer-Encoding: chunked\r\n"
                    b"Connection: close\r\n\r\n"
                    b"5\r\n{\"inp\r\nd\r\nut_ids\":[93]}\r\n0\r\n\r\n")
                big_received.set()
                return
            while len(body) < length:
                body += conn.recv(length - len(body))
            require(headers.get("x-hanabi-credential") == "local-test-token", headers)
            attachment_payload = json.loads(body[:length].decode())
            messages = attachment_payload.get("messages", [])
            require(len(messages) == 1, attachment_payload)
            message = messages[0]
            require(set(message) == {"text", "apply", "attachments"}, message)
            require(message.get("apply") == "after_tool_round", message)
            require("idempotency_key" not in message, message)
            files = message.get("attachments", [])
            if target in ("/sessions/allowlist-local/messages",
                          "/sessions/no-id-local/messages"):
                # The real refusal's shape: one body sentence for every
                # cause, with the code and the echoed state in headers. A
                # registered id means this route lacks its own allowlist
                # entry; absent means no id arrived.
                state = "registered" if "allowlist" in target else "absent"
                response = (b'{"message":"Direct calls to the internal form '
                            b'of this operation are accepted only with an '
                            b'app id on its allowlist, and this call has none."}')
                conn.sendall(
                    b"HTTP/1.1 403 Forbidden\r\n"
                    b"Content-Type: application/json\r\n"
                    b"x-hanabi-error-code: app_id_not_listed\r\n"
                    b"x-hanabi-app-id-state: " + state.encode() + b"\r\n"
                    + f"Content-Length: {len(response)}\r\n".encode()
                    + b"Connection: close\r\n\r\n" + response)
                return
            if target == "/sessions/redirect-local/messages":
                require(message.get("text") == "follow this somewhere else", message)
                require([f.get("name") for f in files] == ["tiny.png"], files)
                with _redirect_lock:
                    redirect_source_posts.append(target)
                location = f"http://127.0.0.1:{redirect_target_port}{target}"
                conn.sendall(
                    b"HTTP/1.1 307 Temporary Redirect\r\n"
                    + f"Location: {location}\r\n".encode()
                    + b"Content-Length: 0\r\n"
                    + b"Connection: close\r\n\r\n")
                return
            if target == "/sessions/reject-local/messages":
                response = b'{"error":"attachment storage unavailable"}'
                conn.sendall(
                    b"HTTP/1.1 503 Service Unavailable\r\n"
                    + b"Content-Type: application/json\r\n"
                    + f"Content-Length: {len(response)}\r\n".encode()
                    + b"Connection: close\r\n\r\n"
                    + response)
                return
            if target == "/sessions/attachment-local/messages":
                require(message.get("text") == "inspect both files", message)
                require([f.get("name") for f in files] ==
                        ["tiny.png", "notes.md"], files)
                require([f.get("media_type") for f in files] ==
                        ["image/png", "text/markdown"], files)
                require([base64.b64decode(f.get("data", "")) for f in files] ==
                        [b"png-bytes", b"# notes\n"], files)
                input_id = 81
            elif target == "/sessions/created-attachment-local/messages":
                require(message.get("text") == "start with evidence", message)
                require([f.get("name") for f in files] == ["notes.md"], files)
                input_id = 91
            elif target == "/sessions/fork-bare/messages":
                require(message.get("text") == "fork with evidence", message)
                require([f.get("name") for f in files] == ["tiny.png"], files)
                input_id = 92
            else:
                raise ProtocolError(target)
            response = json.dumps({"input_ids": [input_id]},
                                  separators=(",", ":")).encode()
            conn.sendall(
                b"HTTP/1.1 202 Accepted\r\n"
                + b"Content-Type: application/json\r\n"
                + f"Content-Length: {len(response)}\r\n".encode()
                + b"Connection: close\r\n\r\n"
                + response)
            posted_targets.add(target)
            if target == "/sessions/attachment-local/messages":
                attachment_received.set()
            return
        if "mux=1" in target:
            from urllib.parse import urlparse, parse_qs
            dial_ids = parse_qs(urlparse(target).query).get("app_id", [])
            # The OS websocket connects to the proxy but asks in origin
            # form, naming the real host in Host; the HTTP callers use
            # absolute form. Either proves the settings proxy was used.
            require(proxied or headers.get("host", "").split(":")[0]
                    in ("socket.example", "web.example"), lines[0])
            note_app_id("dial", dial_ids[0] if dial_ids else None,
                        len(dial_ids))
            require(headers.get("user-agent", "").startswith("Hanabi/"), headers)
        accept = base64.b64encode(
            hashlib.sha1((headers["sec-websocket-key"] +
                          "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
        ).decode()
        conn.sendall((
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
        ).encode())
        attached = False
        while True:
            try:
                envelope = read_frame(conn)
            except EOFError:
                return
            sub = envelope.get("sub", 0)
            command = envelope.get("payload", {})
            kind = command.get("cmd")
            if kind == "attach":
                if attached:
                    send_frame(conn, {"sub": 0, "msg": {
                        "type": "error",
                        "message": "already attached; open another connection"}})
                    continue
                attached = True
            if kind == "input":
                if session_of_sub.get(sub) == "goal-local":
                    with _probe_lock:
                        goal_inputs.append(dict(command))
                        text = command.get("text", "")
                        require(text in ("/goal pause", "/goal resume"), command)
                        require(command.get("apply") == "after_tool_round", command)
                        goal_held["phase"] = (
                            "paused" if text == "/goal pause" else "active")
                        goal_held["revision"] += 1
                        goal_seq[0] += 1
                        seq = goal_seq[0]
                        held = dict(goal_held)
                    # The input's own echo first: words arriving settle
                    # nothing, and a client that took this frame as its
                    # answer would move the chip on its own say-so.
                    send_frame(conn, {"sub": sub, "msg": {
                        "type": "frame", "frame": "durable", "seq": seq,
                        "event": {"type": "user_input", "text": text}}})
                    send_frame(conn, {"sub": sub, "msg": {
                        "type": "frame", "frame": "durable", "seq": seq + 100,
                        "event": {"type": "goal_updated", "goal": held}}})
                    continue
                if session_of_sub.get(sub) == "turn-retract":
                    send_frame(conn, {"sub": sub, "msg": {
                        "type": "frame", "frame": "durable", "seq": 90,
                        "event": {"type": "child_elicitation_update",
                                  "session": "kid-local",
                                  "elicitation": 41,
                                  "cause": 55}}})
                    send_frame(conn, {"sub": sub, "msg": {
                        "type": "frame", "frame": "durable", "seq": 91,
                        "event": {"type": "run_finished"}}})
                    continue
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 70,
                    "event": {"type": "block", "run": 7, "call": 128,
                              "index": 0,
                              "block": {"kind": "text",
                                        "text": "Looking at the ledger now."}}}})
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 71,
                    "event": {
                        "type": "elicitation_requested",
                        "tool": "AskUserQuestion",
                        "message": "Which ledger do we trust?",
                        "requested_schema": _dumps({
                            "type": "object",
                            "properties": {
                                "q1": {"type": "string", "title": "Which?",
                                       "oneOf": [{"const": "ledger"},
                                                 {"const": "rain"}]}}}),
                        "timeout_ms": 600000}}})
                continue
            if kind == "attach":
                state = {}
                if command.get("session_id") == "turn-local":
                    state["pending_elicitations"] = []
                session_of_sub[sub] = command.get("session_id")
                with _probe_lock:
                    attach_counts[command.get("session_id")] = (
                        attach_counts.get(command.get("session_id"), 0) + 1)
                if command.get("session_id") == "ghost-local":
                    send_frame(conn, {"sub": 0, "msg": {
                        "type": "error", "message": "no such session"}})
                    continue
                if command.get("session_id") == "turn-orphan":
                    state["pending_elicitations"] = []
                    state["child_pending_elicitations"] = [{
                        "session": "ghost-local",
                        "elicitation": {
                            "elicitation": 41,
                            "tool": "AskUserQuestion",
                            "message": "the ghost is asking",
                            "requested_schema": _dumps({
                                "type": "object",
                                "properties": {
                                    "q1": {"type": "string",
                                           "title": "Say why"}}}),
                            "timeout_ms": 600000,
                        },
                    }]
                if command.get("session_id") == "kid-local":
                    state["pending_elicitations"] = [{
                        "elicitation": 41,
                        "tool": "AskUserQuestion",
                        "message": "the child is asking",
                        "requested_schema": _dumps({
                            "type": "object",
                            "properties": {
                                "q1": {"type": "string", "title": "Say why"},
                                "q4": {"type": "string", "title": "A file"}}}),
                        "timeout_ms": 600000,
                        "file_keys": ["q4"],
                    }]
                if command.get("session_id") in ("turn-child", "turn-retract"):
                    state["pending_elicitations"] = []
                    state["child_pending_elicitations"] = [
                        {
                            "session": "kid-local",
                            "elicitation": {
                                "elicitation": 41,
                                "tool": "AskUserQuestion",
                                "message": "the child is asking",
                                "requested_schema": _dumps({
                                    "type": "object",
                                    "properties": {
                                        "q1": {"type": "string",
                                               "title": "Say why"},
                                        "q4": {"type": "string",
                                               "title": "A file"}}}),
                                "timeout_ms": 600000,
                            },
                        },
                        {
                            "session": "kid-local",
                            "elicitation": {
                                "elicitation": 42,
                                "tool": "AskUserQuestion",
                                "message": "and asking again",
                                "requested_schema": "",
                                "timeout_ms": 600000,
                            },
                        },
                    ]
                if command.get("session_id") == "turn-settled":
                    state["pending_elicitations"] = [{
                        "elicitation": 71,
                        "tool": "AskUserQuestion",
                        "message": "Which ledger do we trust?",
                        "requested_schema": "",
                        "timeout_ms": 600000,
                    }]
                if command.get("session_id") == "ask-local":
                    state["pending_elicitations"] = [{
                        "elicitation": 41,
                        "tool": "AskUserRichForm",
                        "message": "Which ledger do we trust?",
                        "requested_schema": json.dumps({
                            "type": "object",
                            "properties": {
                                "q1": {
                                    "type": "string",
                                    "title": "Which mismatch?",
                                    "oneOf": [{"const": "ledger"},
                                              {"const": "rain"}],
                                },
                                "q1_other": {"type": "string",
                                             "title": "Other"},
                                "q2": {
                                    "type": "array",
                                    "title": "What may I touch?",
                                    "items": {"anyOf": [{"const": "rows"},
                                                        {"const": "credits"}]},
                                },
                                "q3": {"type": "string", "title": "Notes"},
                                "q4": {"type": "string", "title": "Approval"},
                            },
                        }),
                        "file_keys": ["q4"],
                        "timeout_ms": 600000,
                    }]
                    state["child_pending_elicitations"] = [{
                        "session": "kid-local",
                        "elicitation": {
                            "elicitation": 41,
                            "tool": "AskUserQuestion",
                            "message": "A child is asking too",
                            "requested_schema": "",
                        },
                    }]
                if command.get("session_id") in ("goal-local", "child-local"):
                    with _probe_lock:
                        state = ({"title": "Harvest batch", "running": False,
                                  "control_modes": [], "goal": dict(goal_held)}
                                 if command.get("session_id") == "goal-local"
                                 else {"title": "Ledger diff scan",
                                       "running": True, "control_modes": []})
                        boundary = goal_seq[0] + 100
                    msg = {"type": "hello", "boundary": boundary,
                           "access": "owner",
                           "capabilities": ["halt_v1", "input_idempotency"],
                           "state": state}
                elif command.get("session_id") == "wired-local":
                    state = {
                        "title": "acme_run_" + "a" * 32, "running": False,
                        "control_modes": [], "harness": "acme_code",
                        "origin_application": "acme",
                        "options": {"llm": {"model": "acme-spark-1.2"}},
                        "queue": [{"input": 4, "preview": "queued wired follow-up",
                                   "apply": "after_tool_round",
                                   "principal": {"id_type": "UID",
                                                 "id_data": "1001"}}],
                        "pending_elicitations": [],
                        "child_pending_elicitations": [], "elements": []}
                    msg = {"type": "hello", "boundary": 4, "access": "owner",
                           "capabilities": ["elements_v1", "refile_v1"],
                           "state": state}
                else:
                    msg = {"type": "hello", "capabilities": ["fork_with_prompt_v1"],
                           "state": state}
            elif kind == "resolve_elicitation":
                require(command.get("session") != "gone-local", command)
                require(command.get("elicitation") != 77, command)
                require(command["elicitation"] == 41, command)
                if command.get("session") == "kid-local":
                    require(command["action"] == "decline", command)
                    require("content" not in command, command)
                    send_frame(conn, {"sub": sub, "msg": {
                        "type": "frame", "frame": "durable", "seq": 91,
                        "event": {"type": "child_elicitation_update",
                                  "session": "kid-local", "elicitation": 41,
                                  "cause": 55}}})
                    continue
                require(command["action"] == "accept", command)
                require("session" not in command, command)
                require(command["content"] == {
                    "q1": "rain",
                    "q1_other": "or the bank feed",
                    "q2": ["credits", "rows"],
                    "q3": "check the rain ledger first",
                }, command["content"])
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 90,
                    "event": {"type": "elicitation_resolved",
                              "elicitation": 41, "action": "accept",
                              "content": json.dumps(command["content"]),
                              "by": {"by": "user"}}}})
                continue
            elif kind in ("halt", "resume"):
                with _probe_lock:
                    halt_commands.append({"session": session_of_sub.get(sub),
                                          **dict(command)})
                    boundary = goal_seq[0] + 100
                require(session_of_sub.get(sub) == "child-local", command)
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": boundary + 1,
                    "event": {"type": "session_halted" if kind == "halt"
                              else "session_resumed", "reason": ""}}})
                continue
            elif kind == "probe_goal":
                with _probe_lock:
                    msg = {"type": "probe_catalog",
                           "goal_inputs": list(goal_inputs),
                           "halt_commands": list(halt_commands)}
            elif kind == "page":
                if session_of_sub.get(sub) == "wired-local":
                    msg = {"type": "page", "frames": wired_frames(), "done": True}
                elif session_of_sub.get(sub) == "resume-local":
                    with _probe_lock:
                        page_requests.append({"before": command.get("before"),
                                              "limit": command.get("limit")})
                    msg = resume_page(command)
                else:
                    msg = {"type": "page", "frames": [], "done": True}
            elif kind == "models":
                msg = {"type": "models", "harnesses": [{
                    "harness": "acme_code", "offered": True, "models": [{
                        "model_key": "acme-spark-1.2",
                        "friendly_name": "Acme Spark", "default": True,
                        "effort": {"default": "high", "supported": ["high"]}}]}]}
            elif kind == "nodes":
                msg = {"type": "nodes", "nodes": [{
                    "node_id": "box-1",
                    "attributes": {"os": "linux", "host_class": "box"},
                    "last_seen_unix_ms": 1700000000000}]}
            elif kind == "refile":
                # The command has to arrive in the deployment's namespace;
                # the echo carries it back the same way.
                require(command.get("container") ==
                        {"namespace": "acme_space", "id": "12345"}, command)
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 20,
                    "event": {"type": "container_changed",
                              "container": command["container"]}}})
                continue
            elif kind == "probe_pages":
                with _probe_lock:
                    requests = list(page_requests)
                    page_requests.clear()
                msg = {"type": "probe_pages", "requests": requests}
            elif kind == "create":
                require(command.get("title") == "start with evidence", command)
                require("input" not in command, command)
                msg = {"type": "created",
                       "session": {"session_id": "created-attachment-local"}}
            elif kind == "fork_with_prompt":
                require(command["source_session_id"] == "source-local", 'command["source_session_id"] == "source-local"')
                require(command["prompt"] == "why local?", 'command["prompt"] == "why local?"')
                require(command["title"] == "BTW: why local?", 'command["title"] == "BTW: why local?"')
                require("input" not in command, '"input" not in command')
                msg = {"type": "created", "session": {"session_id": "fork-local"}}
            elif kind == "fork":
                require(command["source_session_id"] == "source-local", 'command["source_session_id"] == "source-local"')
                require("before_seq" not in command, '"before_seq" not in command')
                msg = {"type": "created", "session": {"session_id": "fork-bare"}}
            elif kind == "probe_count":
                with _probe_lock:
                    count = attach_counts.get(command.get("session"), 0)
                msg = {"type": "probe_count",
                       "session": command.get("session"), "count": count}
            elif kind in ("fleet", "list"):
                with _probe_lock:
                    (fleet_asks if kind == "fleet" else list_asks).append(
                        dict(command.get("page") or {}))
                if kind == "list":
                    send_frame(conn, {"sub": 1, "msg": {
                        "type": "frame", "frame": "delta", "seq": 1,
                        "event": {"type": "model_call_started", "call": 1}}})
                msg = catalog_page(command, kind)
            elif kind == "probe_catalog":
                with _probe_lock:
                    msg = {"type": "probe_catalog",
                           "fleet": list(fleet_asks), "list": list(list_asks)}
                    fleet_asks.clear()
                    list_asks.clear()
            elif kind == "mutate_fleet":
                fleet_title[0] = command.get("title", "renamed")
                msg = {"type": "probe_catalog", "fleet": [], "list": []}
            else:
                msg = {"type": "error", "message": f"unexpected {kind}"}
            send_frame(conn, {"sub": sub, "msg": msg})
            if kind == "fleet" and (command.get("page") or {}).get("limit") == 200:
                # The feed's opening page, then a push on the same held
                # connection: a new root, and a row that left.
                send_frame(conn, {"sub": 0, "msg": {
                    "type": "fleet_delta",
                    "upserts": [{"session_id": "pushed-local", "title": "pushed",
                                 "last_seq": 1,
                                 "last_activity_unix_ms": 1700000004000,
                                 "control_modes": []}],
                    "removed": ["old-local"]}})
            if kind == "attach" and command.get("session_id") == "live-local":
                with _probe_lock:
                    live_attaches[0] += 1
                    nth = live_attaches[0]
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 10 * nth,
                    "event": {"type": "user_input", "text": "moved elsewhere"}}})
                if nth == 1:
                    # A redeploy: the session ends by code, not by weather.
                    send_frame(conn, {"sub": sub, "msg": {
                        "type": "detached", "reason": "host_draining"}})
            if kind == "attach" and command.get("session_id") == "attachment-local":
                require(attachment_received.wait(timeout=10),
                        "attachment HTTP route was never called")
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 81,
                    "event": {"type": "user_input", "text": "inspect both files",
                              "files": [
                                  {"media_type": "image/png", "file_id": "9001",
                                   "name": "tiny.png"},
                                  {"media_type": "text/markdown", "file_id": "9002",
                                   "name": "notes.md"},
                              ]}}})
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 82,
                    "event": {"type": "block", "run": 8, "call": 129,
                              "index": 0,
                              "block": {"kind": "text",
                                        "text": "Both attachments arrived."}}}})
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 83,
                    "event": {"type": "run_finished"}}})
            if kind == "attach" and command.get("session_id") == "big-local":
                require(big_received.wait(timeout=15),
                        "large upload never arrived whole")
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 93,
                    "event": {"type": "user_input", "text": "a large file",
                              "files": [{"media_type": "text/markdown",
                                         "file_id": "9003",
                                         "name": "big.md"}]}}})
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 94,
                    "event": {"type": "block", "run": 9, "call": 130,
                              "index": 0,
                              "block": {"kind": "text",
                                        "text": "The large file arrived."}}}})
                send_frame(conn, {"sub": sub, "msg": {
                    "type": "frame", "frame": "durable", "seq": 95,
                    "event": {"type": "run_finished"}}})
    return True


def _stop(_signum, _frame):
    raise KeyboardInterrupt


def _accept_loop(listener):
    idle_window = 5
    served = 0
    while True:
        if serve_connection(listener) is False:
            break
        served += 1
        listener.settimeout(idle_window)
    return served


def _report(served):
    if served == 0:
        raise SystemExit("no client ever connected")
    if "/sessions/attachment-local/messages" not in posted_targets:
        _thread_errors.append("attachment HTTP route was never called")
    with _app_id_lock:
        seen = {family: set(values) for family, values in app_ids_seen.items()}
    want_families = {"dial", "messages", "events", "artifacts", "inbox-get",
                     "inbox-post", "graphql", "web-call", "web-image", "pin"}
    if set(seen) != want_families:
        _thread_errors.append(
            f"app id families seen {sorted(seen)}, want {sorted(want_families)}")
    values = set().union(*seen.values()) if seen else set()
    if values != {"424242"}:
        _thread_errors.append(
            f"the dial and HTTP routes presented {seen}, not one identical id")
    with _redirect_lock:
        source_posts = list(redirect_source_posts)
        target_requests = list(redirect_target_requests)
    if len(source_posts) != 1:
        _thread_errors.append(
            f"redirect source route was POSTed {len(source_posts)} time(s), expected exactly 1")
    if target_requests:
        _thread_errors.append(
            "redirect target received a request:\n" + "\n".join(target_requests))
    for thread in list(_served_threads):
        thread.join(timeout=45)
    for text in _thread_errors:
        print("[harness] PROTOCOL CHECK FAILED:\n" + text, file=sys.stderr)
    for text in _other_errors:
        print("[harness] UNEXPECTED SERVER-THREAD ERROR:\n" + text,
              file=sys.stderr)
    if _thread_errors or _other_errors:
        raise SystemExit(
            f"{len(_thread_errors)} protocol check(s) and "
            f"{len(_other_errors)} unexpected error(s) on connection threads")


def main():
    signal.signal(signal.SIGTERM, _stop)
    parser = argparse.ArgumentParser()
    parser.add_argument("--port-file", required=True)
    args = parser.parse_args()
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(4)
    with open(args.port_file, "w") as out:
        out.write(str(listener.getsockname()[1]))
    listener.settimeout(30)
    target, target_thread = start_redirect_target()
    served = 0
    try:
        served = _accept_loop(listener)
    except KeyboardInterrupt:
        served = len(_served_threads)
    _redirect_target_stop.set()
    target_thread.join(timeout=5)
    target.close()
    if target_thread.is_alive():
        _thread_errors.append("redirect target listener thread did not stop; its count is unverified")
    _report(served)


if __name__ == "__main__":
    main()
