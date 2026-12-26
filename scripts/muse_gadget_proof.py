#!/usr/bin/env python3
"""The Gadget bridge end to end, against a Noise-encrypted reference VM.

Nobody should run a proof against their real Muse, and a mock that skips
the encryption wouldn't prove the part most likely to be wrong. This file
therefore carries a small reference machine: an account service that rotates
a token, a real WebSocket, the responder half of Noise XX, service framing,
history paging, subscriptions, side chats, control registration and Space
files. The normal proof then starts the bridge the way `make muse` does,
talks to it as Hanabi does, and finally puts Hanabi's own composer in front
of it.

    zig build dev-uitest
    python3 scripts/muse_gadget_proof.py

The one thing it can't do is approve Bluetooth pairing in a phone app.
Unit tests replay pairing v5 against the published vector and compile the
real CoreBluetooth helper; a person's phone remains the live check.
"""

import argparse
import base64
import contextlib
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
import time
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import muse_bridge  # noqa: E402
import muse_gadget_bridge as gadget  # noqa: E402
import run_muse  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
GARDEN = "11111111-3333-4444-5555-666666666666"
GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def response_frame(stream, status=200, body=b"", end=True, headers=None):
    held = gadget._field_int(1, status)
    for key, value in (headers or {}).items():
        held += gadget._field_bytes(
            2, gadget._field_bytes(1, key) + gadget._field_bytes(2, value))
    held += gadget._field_bytes(3, body) + gadget._field_int(4, int(end))
    return gadget._field_bytes(
        1, gadget._field_int(1, stream) + gadget._field_bytes(3, held))


def chunk_frame(stream, body, end=False):
    held = gadget._field_bytes(1, body) + gadget._field_int(2, int(end))
    return gadget._field_bytes(
        1, gadget._field_int(1, stream) + gadget._field_bytes(4, held))


class Responder:
    def __init__(self, crypto):
        self.crypto = crypto
        name = b"Noise_XX_25519_AESGCM_SHA256"
        self.h = name + b"\x00" * (32 - len(name))
        self.ck = self.h
        self.cipher = gadget.CipherState(crypto)
        self._mix_hash(b"")

    def _mix_hash(self, data):
        self.h = gadget._hash(self.h, data)

    def _mix_key(self, data):
        self.ck, key = gadget._hkdf_two(self.ck, data)
        self.cipher = gadget.CipherState(self.crypto, key)

    def _encrypt(self, data):
        held = self.cipher.encrypt(data, self.h)
        self._mix_hash(held)
        return held

    def _decrypt(self, data):
        held = self.cipher.decrypt(data, self.h)
        self._mix_hash(data)
        return held

    def handshake(self, first, third):
        remote = first[:32]
        self._mix_hash(remote)
        self._decrypt(first[32:])
        ephemeral = self.crypto.x25519()
        static = self.crypto.x25519()
        self._mix_hash(ephemeral[1])
        self._mix_key(self.crypto.dh("x25519", ephemeral[0], remote))
        held = ephemeral[1] + self._encrypt(static[1])
        self._mix_key(self.crypto.dh("x25519", static[0], remote))
        return held + self._encrypt(b""), (ephemeral, static)

    def finish(self, message, keys):
        ephemeral, _ = keys
        remote_static = self._decrypt(message[:48])
        self._mix_key(self.crypto.dh("x25519", ephemeral[0], remote_static))
        self._decrypt(message[48:])
        receive, send = gadget._hkdf_two(self.ck, b"")
        return (gadget.CipherState(self.crypto, send),
                gadget.CipherState(self.crypto, receive))


class Reference:
    """One account service and one Muse machine, with no shortcuts."""

    def __init__(self, crypto, history=None, known=None):
        self.crypto = crypto
        self.lock = threading.RLock()
        self.requests = []
        self.sent = []
        self.registered = None
        self.refreshes = 0
        self.wakes = 0
        self.access = "old-access"
        self.seq = 100
        self.history = history if history is not None else self.default_history()
        self.sessions = {None: [], GARDEN: []}
        self.histories = {GARDEN: [
            {"seq": 11, "event_name": "message.user", "message_id": "g-old",
             "role": "user", "display_text": "old", "session_id": GARDEN,
             "created_at": 1781001000},
            {"seq": 12, "event_name": "message.assistant",
             "message_id": "g-reply", "role": "assistant",
             "display_text": "older", "session_id": GARDEN,
             "created_at": 1781001060},
            {"seq": 13, "event_name": "message.assistant",
             "message_id": "g-new", "role": "assistant",
             "display_text": "The tomatoes ripened while Hanabi was closed.",
             "session_id": GARDEN, "created_at": 1781009000}]}
        self.active = None
        self.sessions.update({name: [] for name in (known or [])})
        self.queued = {}
        self.files = {
            "workspace/ts-spaces/garden-clock/.space-build/index.html":
                b"<!doctype html><title>Garden clock</title>"
                b"<script type=module src=app.js></script><h1>Garden clock</h1>",
            "workspace/ts-spaces/garden-clock/.space-build/app.js":
                b"document.body.dataset.ready='yes';\n" + b"// soil\n" * 40000,
        }
        self.account_server = ThreadingHTTPServer(("127.0.0.1", 0), self._account())
        self.account_server.daemon_threads = True
        threading.Thread(target=self.account_server.serve_forever,
                         daemon=True).start()
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(5)
        threading.Thread(target=self._accept, daemon=True).start()

    @property
    def api_url(self):
        return "http://127.0.0.1:%d" % self.account_server.server_address[1]

    @property
    def noise_url(self):
        return "ws://127.0.0.1:%d/v1/noise?vm_id=vm-1" % self.listener.getsockname()[1]

    def close(self):
        self.account_server.shutdown()
        self.listener.close()

    def default_history(self):
        return [
            {"seq": 1, "event_name": "message.user", "message_id": "u-old",
             "role": "user", "display_text": "Plan the balcony garden",
             "created_at": 1781000000},
            {"seq": 2, "event_name": "message.assistant",
             "message_id": "assistant-msg-a-old", "role": "assistant",
             "payload": {"display_text":
                         "A balcony garden that earns its space starts with "
                         "three containers and one shaded corner.",
                         "created_at_ms": 1781000060000,
                         "widgets": [{"kind": "space_build_completed",
                                      "data": {"space_slug": "garden-clock",
                                               "display_name": "Garden clock",
                                               "construction_status": "completed"}}]}},
            {"seq": 3, "event_name": "message.user", "message_id": "u-next",
             "role": "user", "display_text": "Keep it simple in July",
             "created_at": "2026-06-09T12:00:00Z"},
            {"seq": 4, "event_name": "message.assistant",
             "message_id": "a-tip", "role": "assistant",
             "display_text": "July stays simple, and this is the tip.",
             "created_at": 1781010000},
        ]

    def _account(self):
        reference = self

        class Account(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def _json(self, status, held):
                raw = json.dumps(held).encode()
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

            def do_GET(self):
                if self.path != "/fetch_vms":
                    return self._json(404, {})
                if self.headers.get("Authorization") != "Bearer " + reference.access:
                    return self._json(401, {})
                self._json(200, {"vm_list": [
                    {"vm_id": "vm-other", "vm_url": "wss://other.example/",
                     "vm_auth_token": "other", "default": False},
                    {"vm_id": "vm-1", "vm_name": "Muse",
                     "vm_ws_url": "wss://vm.example/",
                     "vm_auth_token": "vm-token", "default": True,
                     "vm_state": "RUNNING"}]})

            def do_POST(self):
                length = int(self.headers.get("Content-Length") or 0)
                body = json.loads(self.rfile.read(length) or b"{}")
                if self.path == "/device_token/refresh":
                    assert self.headers.get("Authorization") == \
                        "Bearer hatch_refresh:refresh-secret"
                    assert body["device_id"] == "gadget-000001"
                    reference.refreshes += 1
                    reference.access = "fresh-access"
                    return self._json(200, {"payload": {
                        "access_token": "fresh-access",
                        "refresh_token": "hatch_refresh:rotated-secret"}})
                if self.path == "/vm/wake":
                    reference.wakes += 1
                    return self._json(200, {"ok": True})
                self._json(404, {})
        return Account

    def _accept(self):
        while True:
            try:
                sock, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self._connection, args=(sock,),
                             daemon=True).start()

    def _connection(self, sock):
        held = b""
        while b"\r\n\r\n" not in held:
            piece = sock.recv(4096)
            if not piece:
                return
            held += piece
        head, _, rest = held.partition(b"\r\n\r\n")
        lines = head.decode("latin1").split("\r\n")
        headers = {k.lower(): v.strip() for k, v in
                   (line.split(":", 1) for line in lines[1:] if ":" in line)}
        if headers.get("authorization") != "Bearer vm-token":
            sock.sendall(b"HTTP/1.1 401 Nope\r\nContent-Length: 0\r\n\r\n")
            sock.close()
            return
        accept = base64.b64encode(hashlib.sha1(
            (headers["sec-websocket-key"] + GUID).encode()).digest()).decode()
        sock.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                      "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n"
                      % accept).encode())
        wire = _Wire(sock, rest)
        responder = Responder(self.crypto)
        second, keys = responder.handshake(wire.receive(), None)
        wire.send(second)
        send_cipher, receive_cipher = responder.finish(wire.receive(), keys)
        session = _Session(self, wire, send_cipher, receive_cipher)
        self.active = session
        session.run()

    def push(self, session, event):
        """A message from the phone, down the live subscription."""
        target = self.active.subscriptions[session]
        self.active.transmit(chunk_frame(
            target, json.dumps(event).encode() + b"\n"))


class _Wire:
    def __init__(self, sock, buffer=b""):
        self.sock, self.buffer, self.lock = sock, buffer, threading.Lock()

    def _read(self, count):
        while len(self.buffer) < count:
            piece = self.sock.recv(65536)
            if not piece:
                raise OSError("closed")
            self.buffer += piece
        held, self.buffer = self.buffer[:count], self.buffer[count:]
        return held

    def receive(self):
        while True:
            first, second = self._read(2)
            opcode, length = first & 15, second & 127
            if length == 126:
                length = struct.unpack("!H", self._read(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._read(8))[0]
            mask = self._read(4) if second & 128 else None
            payload = self._read(length) if length else b""
            if mask:
                payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
            if opcode == 8:
                raise OSError("closed")
            if opcode == 9:
                self.send(payload, 10)
                continue
            if opcode == 2:
                return payload

    def send(self, payload, opcode=2):
        head = bytearray([128 | opcode])
        if len(payload) < 126:
            head.append(len(payload))
        elif len(payload) < 65536:
            head.append(126); head += struct.pack("!H", len(payload))
        else:
            head.append(127); head += struct.pack("!Q", len(payload))
        with self.lock:
            self.sock.sendall(bytes(head) + payload)


class _Session:
    def __init__(self, reference, wire, send, receive):
        self.ref, self.wire = reference, wire
        self.send_cipher, self.receive_cipher = send, receive
        self.assembler = gadget.FrameAssembler()
        self.uploads = {}
        self.subscriptions = {}
        self.control = None

    def transmit(self, frame):
        for chunk in gadget.frame_chunks(frame):
            self.wire.send(self.send_cipher.encrypt(chunk))

    def run(self):
        with contextlib.suppress(OSError, gadget.BridgeError):
            while True:
                plain = self.assembler.decode(
                    self.receive_cipher.decrypt(self.wire.receive()))
                if plain is None:
                    continue
                envelope = gadget._fields(plain)
                service = gadget._get_int(envelope, 1)
                frame = gadget._fields(gadget._get_bytes(envelope, 2))
                stream = gadget._get_int(frame, 1)
                if 5 in frame:
                    self.uploads.pop(stream, None)
                    self.subscriptions = {k: v for k, v in self.subscriptions.items()
                                          if v != stream}
                    continue
                if 2 in frame:
                    held = gadget._fields(gadget._get_bytes(frame, 2))
                    headers = {}
                    for raw in held.get(3, []):
                        pair = gadget._fields(raw)
                        headers[gadget._get_bytes(pair, 1).decode().lower()] = \
                            gadget._get_bytes(pair, 2).decode()
                    request = {
                        "service": service,
                        "method": gadget._get_bytes(held, 1).decode(),
                        "path": gadget._get_bytes(held, 2).decode(),
                        "headers": headers,
                        "body": gadget._get_bytes(held, 4),
                        "end": bool(gadget._get_int(held, 5))}
                    if request["end"]:
                        self.handle(stream, request)
                    else:
                        self.uploads[stream] = request
                        if request["path"] == "/api/gadget/control":
                            self.control = stream
                            self.transmit(response_frame(stream, 200, b"", False))
                elif 4 in frame:
                    held = gadget._fields(gadget._get_bytes(frame, 4))
                    data = gadget._get_bytes(held, 1)
                    request = self.uploads.get(stream)
                    if request is None:
                        continue
                    if stream == self.control:
                        self._control(data)
                        continue
                    request["body"] += data
                    if gadget._get_int(held, 2):
                        del self.uploads[stream]
                        self.handle(stream, request)

    def _control(self, data):
        while len(data) >= 4:
            length = struct.unpack_from("<I", data)[0]
            raw, data = data[4:4 + length], data[4 + length:]
            if not raw:
                continue
            message = json.loads(raw)
            if message.get("method") == "link.register":
                self.ref.registered = message
                answer = json.dumps({"id": message["id"], "ok": True}).encode()
                self.transmit(chunk_frame(
                    self.control, struct.pack("<I", len(answer)) + answer))

    def _events(self, session, user_id, prompt):
        ref = self.ref
        with ref.lock:
            ref.seq += 1
            first = ref.seq
        if "feed the tomatoes" in prompt:
            pieces = ["Feed the tomatoes, go easy on the lettuce. ",
                      "Compost at sowing is enough for the greens."]
        elif "market" in prompt:
            pieces = ["Put the market first, before closing time. ",
                      "Then the garden can take the afternoon."]
        else:
            pieces = ["A direct answer from Muse. ",
                      "No browser touched it."]
        reply = "r-%d" % first
        def event(name, seq, **payload):
            if session:
                payload["session_id"] = session
            return {"type": "event", "event": name, "seq": seq,
                    "payload": payload}
        return [
            event("message.user", first, message_id=user_id,
                  display_text=prompt),
            event("delta.text_append", first + 1000, message_id=reply,
                  text=pieces[0]),
            event("delta.text_append", first + 1001, message_id=reply,
                  text=pieces[1]),
            event("delta.message_done", first + 1002, message_id=reply,
                  display_text="".join(pieces)),
            event("task.status", first + 1003, status="completed",
                  task_id="task-%d" % first,
                  reply_to_message_id=user_id)], "".join(pieces)

    def handle(self, stream, request):
        ref, path = self.ref, request["path"]
        with ref.lock:
            ref.requests.append((request["service"], request["method"], path))
        parsed = urllib.parse.urlparse(path)
        if parsed.path == "/chat/history":
            query = urllib.parse.parse_qs(parsed.query)
            limit = int(query.get("limit", ["1"])[0])
            after = int(query.get("after_seq", ["0"])[0])
            before = int(query.get("before_seq", ["0"])[0])
            session = query.get("session_id", [None])[0]
            if session and session not in ref.sessions:
                self.transmit(response_frame(stream, 404, b""))
                return
            with ref.lock:
                held = ref.histories.get(session, ref.history if not session else [])
                rows = list(held)
            if after:
                rows = [r for r in rows if r["seq"] > after]
                page = rows[:limit]
            elif before:
                rows = [r for r in rows if r["seq"] < before]
                page = rows[-limit:]
            else:
                # The SDK's limit=1 is the latest message: a plain page is
                # the newest window, never the beginning.
                page = rows[-limit:]
            raw = json.dumps({"ok": True, "result": {
                "chat_events": page, "has_more": len(rows) > len(page)}}).encode()
            # Split the body, so reassembly gets exercised on ordinary reads.
            self.transmit(response_frame(stream, 200, raw[:40], False))
            self.transmit(chunk_frame(stream, raw[40:], True))
            return
        if parsed.path.startswith("/fs/raw/"):
            name = urllib.parse.unquote(parsed.path[8:])
            data = ref.files.get(name)
            if data is None:
                self.transmit(response_frame(stream, 404, b""))
                return
            found = (request["headers"].get("range") or "")
            if found.startswith("bytes="):
                first, last = [int(x) for x in found[6:].split("-", 1)]
                piece = data[first:last + 1]
                self.transmit(response_frame(
                    stream, 206, piece, True,
                    {"Content-Range": "bytes %d-%d/%d" % (
                        first, first + len(piece) - 1, len(data))}))
            else:
                self.transmit(response_frame(stream, 200, data))
            return
        body = json.loads(request["body"] or b"{}")
        session = body.get("session_id")
        if parsed.path == "/chat/subscribe":
            if session and session not in ref.sessions:
                self.transmit(response_frame(stream, 404, b""))
                return
            self.subscriptions[session] = stream
            self.transmit(response_frame(stream, 200, b"", False))
            queued = ref.queued.pop(session, [])
            for event in queued:
                self.transmit(chunk_frame(
                    stream, json.dumps(event).encode() + b"\n"))
            return
        if parsed.path == "/chat/stream":
            prompt = body["message"]
            with ref.lock:
                fresh = bool(session and session not in ref.sessions)
                ref.sessions.setdefault(session, [])
                ref.seq += 1
                user_id = "u-%d" % ref.seq
                ref.sent.append((session, prompt, body))
                events, reply = self._events(session, user_id, prompt)
                if session is None:
                    ref.history += [
                        {"seq": ref.seq, "event_name": "message.user",
                         "message_id": user_id, "role": "user",
                         "display_text": prompt,
                         "created_at": int(time.time())},
                        {"seq": ref.seq + 1, "event_name": "message.assistant",
                         "message_id": "r-%d" % ref.seq, "role": "assistant",
                         "display_text": reply,
                         "created_at": int(time.time())}]
                    ref.seq += 1
            result = {"message_id": user_id}
            if session:
                result.update({"session_id": session, "is_thread": True})
            self.transmit(response_frame(
                stream, 200, json.dumps({"ok": True, "result": result}).encode()))
            target = self.subscriptions.get(session)
            if target is None:
                ref.queued[session] = events
            else:
                for event in events:
                    raw = json.dumps(event).encode() + b"\n"
                    # A split line is deliberate: NDJSON isn't chunk-aligned.
                    self.transmit(chunk_frame(target, raw[:17]))
                    self.transmit(chunk_frame(target, raw[17:]))
            return
        self.transmit(response_frame(stream, 404, b""))


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def check(condition, said):
    if not condition:
        raise AssertionError(said)
    print("  %s" % said)


def ask(config, chat, messages):
    request = urllib.request.Request(
        config.base_url + "/chat/completions",
        data=json.dumps({"model": "muse-spark", "stream": True,
                         "hanabi_chat": chat, "messages": messages}).encode(),
        headers={"Content-Type": "application/json"})
    pieces = []
    with urllib.request.urlopen(request, timeout=120) as answer:
        for line in answer:
            line = line.decode().strip()
            if not line.startswith("data: ") or line == "data: [DONE]":
                continue
            frame = json.loads(line[6:])
            if "error" in frame:
                raise AssertionError("the bridge refused: %s" % frame["error"])
            piece = frame["choices"][0]["delta"].get("content") or ""
            if piece:
                pieces.append(piece)
    return pieces


def turn(role, text):
    return {"role": role, "content": text}


def seed_pairing(directory, api_url):
    directory.mkdir(parents=True, exist_ok=True)
    gadget.write_private(directory / "identity.json",
                         {"mac": "02:00:00:00:00:01"})
    # Deliberately stale: fetch_vms answers 401 once, and the bridge has to
    # rotate this pair before it can find the machine.
    gadget.write_private(directory / "pairing.json", {
        "access_token": "stale-access",
        "refresh_token": "hatch_refresh:refresh-secret",
        "token_type": "device", "node_id": "gadget-000001", "api_url_v2": "", "noise_host": "",
        "access_token_saved_at": int(time.time())})
    gadget.write_private(directory / "sdk_token", "mgst_" + "A" * 43 + "\n")


def app_phase(exe, home, settings, config, out):
    held = home / "Library" / "Application Support" / "hanabi"
    held.mkdir(parents=True, exist_ok=True)
    chat = "cp4_muse_muse-main"
    (held / "settings.json").write_text(json.dumps({
        "window_width": 1500, "window_height": 900,
        "open_tabs": [chat], "active_tab": chat, "theme": "dark",
        "visual_migration": 1, "session_grouping": "status",
        "collapsed_sections": ["needs_you", "recent", "archived"]}) + "\n")
    script = out / "muse-gadget.e2e"
    script.write_text(
        "wait_wall 3\n"
        'expect_text "MUSE"\n'
        'expect_text_drawn "A balcony garden that earns its space" within=600\n'
        "expect_web_mounts 0 within=180\n"
        "click_ui composer_reply_input\n"
        'type "How often should I feed the tomatoes once fruit sets?"\n'
        "key ENTER\n"
        'expect_text_drawn "Feed the tomatoes, go easy on the lettuce" within=900\n'
        'expect_text_drawn "Compost at sowing is enough" within=900\n'
        "wait_wall 3\n"
        "expect_web_mounts 0 within=180\n"
        "mouse_move 750 860\n"
        "wait_frames 30\n"
        "screenshot %s\n" % (out / "hanabi.png"))
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("HANABI_", "XDG_")) and k != "MUSE_API_KEY"}
    env.update({"HOME": str(home), "HANABI_SETTINGS_JSON": str(settings),
                "HANABI_CONFIG": str(home / "no-such-config.json"),
                "HANABI_CACHE_DIR": str(home / "cache"),
                "HANABI_TOKEN_FILE": str(home / "token.json"),
                "HANABI_BACKEND": "mock", "HANABI_MOCK_NOW": "1781524800",
                "HANABI_PASTEBOARD_NAME": "hanabi-muse-gadget-%d" % os.getpid(),
                "TZ": "UTC"})
    log = out / "hanabi.log"
    with open(log, "wb") as handle:
        done = subprocess.run([str(exe), "--e2e", str(script)], cwd=ROOT,
                              env=env, stdout=handle,
                              stderr=subprocess.STDOUT, timeout=300)
    if done.returncode != 0:
        print("\n".join(log.read_text(errors="replace").splitlines()[-60:]))
        raise AssertionError("Hanabi's own run failed; log at %s" % log)
    check((out / "hanabi.png").is_file(),
          "Hanabi drew the imported main chat natively and photographed it")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output/dev/hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output/muse-gadget-proof"))
    parser.add_argument("--no-app", action="store_true")
    args = parser.parse_args()
    out = Path(args.out)
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    if not args.no_app and not os.access(args.exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % args.exe, file=sys.stderr)
        return 2
    work = Path(tempfile.mkdtemp(prefix="hanabi-gadget-proof.", dir="/tmp"))
    home = work / "home"; home.mkdir()
    settings = work / ".settings.json"
    settings.write_text(json.dumps({"chat_providers": [{
        "id": "muse", "name": "Muse", "kind": "openai_compat",
        "base_url": "http://127.0.0.1:8000/v1",
        "api_key_env": "MUSE_API_KEY", "model": "muse-spark"}]}, indent=2))
    config_env = {
        "HOME": str(home),
        "HANABI_SETTINGS_JSON": str(settings),
        "HANABI_MUSE_CONFIG_DIR": str(home / ".config" / "hanabi"),
        "HANABI_CHAT_PROVIDER_DIR": str(
            home / "Library" / "Application Support" / "hanabi" / "chat-providers"),
        "HANABI_MUSE_GADGET_DIR": str(
            home / "Library" / "Application Support" / "MuseGadgetPair"),
        "HANABI_MUSE_BRIDGE_PORT": str(free_port()),
        "HANABI_MUSE_HISTORY_LIMIT": "2",
    }
    os.environ.update(config_env)
    config = muse_bridge.Config()
    crypto = gadget.Crypto(config)
    reference = Reference(crypto)
    bridge = None
    try:
        os.environ["HANABI_MUSE_GADGET_API_URL"] = reference.api_url
        os.environ["HANABI_MUSE_GADGET_NOISE_URL"] = reference.noise_url
        config = muse_bridge.Config()
        seed_pairing(gadget.gadget_dir(config), reference.api_url)
        stale = config.store_dir() / "muse"
        stale.mkdir(parents=True, exist_ok=True)
        (stale / ("muse-%s.json" % GARDEN)).write_text(json.dumps({
            "version": 1, "provider": "muse", "chat": "muse-" + GARDEN,
            "title": "Balcony garden plan", "title_is_human": False,
            "model": "muse-spark", "created_at": 1781100000,
            "updated_at": 1781100000, "archived": False, "next_seq": 3,
            "messages": [
                {"id": 1, "role": "user", "text": "old",
                 "created_at": 1781100000, "local_id": "", "complete": True},
                {"id": 2, "role": "assistant", "text": "older",
                 "created_at": 1781100000, "local_id": "", "complete": True}]}))
        print("=== muse gadget proof: reference VM, Noise, scratch home ===")
        _, bridge = run_muse.setup_gadget(config)
        # Setup answers when the bridge is listening, because `make muse`
        # opens the window there. This proof is about what the import
        # brought, so it waits for /health to say the import is done --
        # the wait a person no longer spends in front of a terminal.
        for _ in range(300):
            health = json.loads(urllib.request.urlopen(
                "http://127.0.0.1:%d/health" % config.port).read())
            if not health.get("importing") and reference.registered:
                break
            time.sleep(0.1)
        check(not health.get("importing"),
              "the bridge answered before its import finished")
        check(reference.refreshes == 1,
              "a stale access token rotated once through device_token/refresh")
        saved = json.loads((gadget.gadget_dir(config) / "pairing.json").read_text())
        check(saved["access_token"] == "fresh-access"
              and oct((gadget.gadget_dir(config) / "pairing.json").stat().st_mode)[-3:] == "600",
              "the rotated pairing is back on disk, private")
        check(reference.registered
              and reference.registered["params"]["device_family"] == "gadget",
              "the bridge registered on POST /api/gadget/control")
        store = json.loads((config.store_dir() / "muse" / "muse-main.json").read_text())
        check(len(store["messages"]) == 4
              and store["messages"][1]["local_id"] == "muse-gadget:assistant-msg-a-old"
              and store["messages"][1]["created_at"] == 1781000060,
              "history paged both ways to the tip and kept Muse's ids and times")
        check(store["messages"][-1]["text"].endswith("this is the tip.")
              and store["updated_at"] == 1781010000,
              "the chat's time is its newest message, not the import")
        garden = json.loads((config.store_dir() / "muse"
                             / ("muse-%s.json" % GARDEN)).read_text())
        check(garden["messages"][-1]["text"].startswith("The tomatoes ripened")
              and garden["updated_at"] == 1781009000
              and len(garden["messages"]) == 3,
              "a stale web side chat refreshed by session_id on startup")
        for _ in range(50):
            if reference.active and None in reference.active.subscriptions:
                break
            time.sleep(0.1)
        reference.push(None, {"type": "event", "event": "message.user",
                              "seq": 500,
                              "payload": {"message_id": "phone-1",
                                          "display_text": "Typed on the phone just now",
                                          "created_at": 1781020000}})
        for _ in range(50):
            store = json.loads((config.store_dir() / "muse"
                                / "muse-main.json").read_text())
            if store["messages"][-1]["text"].startswith("Typed on the phone"):
                break
            time.sleep(0.1)
        check(store["messages"][-1]["text"] == "Typed on the phone just now"
              and store["updated_at"] == 1781020000,
              "a phone message arrived live in the store, no relaunch")
        spaces = urllib.request.urlopen(
            "http://127.0.0.1:%d/spaces/" % config.port).read().decode()
        page = urllib.request.urlopen(
            "http://127.0.0.1:%d/spaces/garden-clock/index.html" % config.port).read()
        script = urllib.request.urlopen(
            "http://127.0.0.1:%d/spaces/garden-clock/app.js" % config.port).read()
        check("Garden clock" in spaces and b"Garden clock" in page
              and len(script) > 300000,
              "a finished Space and its ranged bundle serve locally")
        models = json.loads(urllib.request.urlopen(config.base_url + "/models").read())
        check(models["data"][0]["id"] == "muse-spark", "/v1/models answers")

        first = "Plan my Saturday so the market comes first"
        pieces = ask(config, "c1", [turn("user", first)])
        session = reference.sent[-1][0]
        check(session and session != GARDEN and "closing time" in "".join(pieces),
              "an unknown session_id created a side chat and streamed back")
        reply = "".join(pieces)
        ask(config, "c1", [turn("user", first), turn("assistant", reply),
                            turn("user", "And in July?")])
        check(reference.sent[-1][0] == session
              and reference.sent[-1][1] == "And in July?",
              "the follow-up returned to that side chat with only new words")
        ask(config, "muse-" + GARDEN,
            [turn("user", "old"), turn("assistant", "older"),
             turn("user", "How often should I water it?")])
        check(reference.sent[-1][0] == GARDEN
              and reference.sent[-1][1] == "How often should I water it?",
              "a known imported thread answers in its own session")
        try:
            urllib.request.urlopen(urllib.request.Request(
                config.base_url + "/models",
                headers={"Origin": "https://example.com"}), timeout=5)
            raise AssertionError("a web page's Origin wasn't refused")
        except urllib.error.HTTPError as error:
            check(error.code == 403, "a web page can't spend the account")
        if not args.no_app:
            app_phase(args.exe, home, settings, config, out)
            check(reference.sent[-1][0] is None
                  and "feed the tomatoes" in reference.sent[-1][1],
                  "Hanabi's composer sent to the real main conversation")
        print("muse gadget proof: everything passed; pictures and logs in %s" % out)
        return 0
    except AssertionError as error:
        print("muse gadget proof: %s" % error, file=sys.stderr)
        return 1
    finally:
        run_muse.stop(bridge)
        reference.close()
        crypto.close()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
