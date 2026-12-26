#!/usr/bin/env python3
"""Muse in Hanabi through the published Gadget protocol, with no Chrome.

`make muse` pairs this Mac with Muse once, as a community gadget, and then
this bridge speaks to the reader's own Muse machine directly. Hanabi sees
the same OpenAI-shaped completions server it always has, on
http://127.0.0.1:18610/v1. Behind it there's no rendered page to scrape:
the bridge refreshes the paired device token when Muse asks it to, finds
the default machine, opens the Noise-encrypted WebSocket the Gadget SDK
documents, imports the main conversation from ``GET /chat/history``, sends
turns with ``POST /chat/stream`` while following ``POST /chat/subscribe``,
and serves finished Spaces from the workspace files Muse built.

The protocol choices that matter are easy to lose, so they're named here:

  * Pairing files live in ``~/Library/Application Support/MuseGadgetPair``,
    the directory the Apache-2.0 macOS client already uses. A pairing made
    there works here without another trip through Bluetooth, and the files
    stay private (0600 in a 0700 directory). Tokens never appear in a log,
    an argument or an error sentence.
  * A ``session_id`` Muse has never seen creates a side chat; that's the
    SDK's documented behavior, not a guess. Subscribing to an unknown id
    answers 404, so a fresh chat sends its first message first and only
    then subscribes. Hanabi's counted local chat names never become session
    ids directly, because another Mac counts from the same numbers. The
    bridge mints a UUID per chat and keeps the join in its private state.
  * History can be flat or carry a payload, and it doesn't promise every
    field under one spelling. The reader accepts the shapes the published
    clients actually consume, keeps Muse's message id in ``local_id``, and
    pages forward with ``after_seq`` while Muse says there's more.
  * The loopback server refuses a web page's Origin on every chat route.
    Spaces are the one deliberate exception, and only for their own origin:
    a Space has to load its own scripts, but it can't spend the account by
    calling the completions route beside it.

Noise, pairing v5, the wire framing and reply tracking are adapted from
the official Apache-2.0 SDK at https://github.com/meta/muse-gadget-sdk and
the Apache-2.0 macOS client at https://github.com/wong2/muse-client, whose
CoreBluetooth helper solved pairing on a Mac. History widgets and Space
bundles follow https://github.com/datasurfer82/r1-muse. See
``scripts/muse_gadget/NOTICE``.

Python's standard library hasn't got X25519, P-256 or AES-GCM, and asking
a fresh clone to install packages for three primitives would be silly when
macOS ships them in CryptoKit. ``scripts/muse_gadget/CryptoHelper.swift``
is that small helper, compiled once per source change into the user's
cache. Everything else, WebSocket included, is the standard library.
"""

import base64
import contextlib
import getpass
import hashlib
import hmac
import html
import json
import mimetypes
import os
import queue
import re
import secrets
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import muse_bridge  # noqa: E402
from muse_bridge import BridgeError, ClientGone, Config  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
NATIVE = Path(__file__).resolve().parent / "muse_gadget"
SERVICE = "hanabi-muse-gadget-bridge"
MODEL = muse_bridge.MODEL
USER_AGENT = "hanabi-muse-gadget/1.0"
API_URLS = ("https://api.muse.ai", "https://hatch-api.meta.ai")
NOISE_HOST = "hatch.metaaivm.com"
SDK_TOKEN_URL = "https://gadgets.muse.ai/settings/sdk-tokens"
REFRESH_HOLD_SECONDS = 300
MAX_EVENT_BYTES = 1024 * 1024
MAX_RESPONSE_BYTES = 16 * 1024 * 1024
SPACE_SLUG = re.compile(r"[a-z0-9][a-z0-9-]{0,63}\Z")
UUID_TEXT = re.compile(
    r"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\Z", re.I)
SDK_TOKEN = re.compile(r"mgst_[A-Za-z0-9_-]{42}[AEIMQUYcgkosw048]\Z")
CONTROL = re.compile("[\x00-\x08\x0b-\x1f\x7f-\x9f\ud800-\udfff]")


class ProtocolError(BridgeError):
    """Muse said something the published protocol doesn't allow."""


class HttpStatus(BridgeError):
    def __init__(self, status, path):
        super().__init__("Muse answered HTTP %d for %s" % (status, path))
        self.status = status
        self.path = path


class RefreshDeferred(BridgeError):
    pass


def gadget_dir(config):
    named = config.env.get("HANABI_MUSE_GADGET_DIR")
    if named:
        return Path(named)
    if sys.platform == "darwin":
        return (config.home / "Library" / "Application Support"
                / "MuseGadgetPair")
    return config.config_dir / "muse-gadget"


def gadget_state_path(config):
    return config.config_dir / "muse-gadget-state.json"


def _private_dir(path):
    path.mkdir(parents=True, exist_ok=True)
    os.chmod(path, 0o700)


def write_private(path, data):
    """One whole private file or the old one, never a torn middle."""
    path = Path(path)
    _private_dir(path.parent)
    if isinstance(data, (dict, list)):
        data = json.dumps(data, ensure_ascii=False, indent=2) + "\n"
    if isinstance(data, str):
        data = data.encode()
    held = path.parent / (".%s.%s.tmp" % (path.name, uuid.uuid4()))
    handle = os.open(held, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(handle, "wb") as out:
            out.write(data)
            out.flush()
            os.fsync(out.fileno())
        os.chmod(held, 0o600)
        os.replace(held, path)
        directory = os.open(path.parent, os.O_RDONLY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        with contextlib.suppress(OSError):
            held.unlink()


def _json_file(path):
    held = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(held, dict):
        raise ValueError("not an object")
    return held


def _required(held, key, label):
    value = held.get(key)
    if not isinstance(value, str) or not value:
        raise BridgeError("the Muse pairing hasn't got %s" % label)
    return value


@contextlib.contextmanager
def pair_lock(directory, wait=0):
    """The pairing directory's own lock, in the shape other clients use."""
    _private_dir(directory)
    path = directory / "pair.lock"
    deadline = time.monotonic() + wait
    handle = None
    while handle is None:
        try:
            handle = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        except FileExistsError:
            if time.monotonic() >= deadline:
                raise BridgeError(
                    "another Muse pairing or token refresh is using %s; "
                    "wait a moment, and if nothing is running, remove "
                    "pair.lock there" % directory)
            time.sleep(0.025)
    try:
        os.write(handle, str(os.getpid()).encode())
        yield
    finally:
        os.close(handle)
        with contextlib.suppress(OSError):
            path.unlink()


# --- The CryptoKit helper ---------------------------------------------------
#
# One process, one request per line. The lock matters more than it looks:
# Noise nonces advance in Python, but two threads interleaving their pipe
# traffic would still read each other's answers.


def _helper_cache(config):
    named = config.env.get("HANABI_MUSE_GADGET_CACHE")
    if named:
        return Path(named)
    if sys.platform == "darwin":
        return config.home / "Library" / "Caches" / "hanabi" / "muse-gadget"
    return config.config_dir / "muse-gadget-cache"


def _compile_swift(config, sources, output, frameworks=(), say=lambda text: None):
    if sys.platform != "darwin":
        raise BridgeError("the Muse Gadget setup currently supports macOS; "
                          "`make muse-web` is the browser fallback")
    digest = hashlib.sha256()
    for source in sources:
        digest.update(Path(source).read_bytes())
    digest.update(os.uname().machine.encode())
    destination = _helper_cache(config) / digest.hexdigest()[:20]
    made = destination / output
    if os.access(made, os.X_OK):
        return made
    say("==> muse: compiling the small macOS helper (once; Xcode Command "
        "Line Tools provide swiftc)")
    _private_dir(destination.parent)
    work = destination.parent / ("build-%d" % os.getpid())
    shutil.rmtree(work, ignore_errors=True)
    _private_dir(work)
    try:
        target = work / output
        target.parent.mkdir(parents=True, exist_ok=True)
        args = ["xcrun", "swiftc", "-O", "-swift-version", "5"]
        found = subprocess.run(["xcrun", "--find", "swiftc"],
                               capture_output=True, text=True)
        compiler = Path(found.stdout.strip())
        for parent in compiler.parents:
            sdk = (parent / "Platforms" / "MacOSX.platform" / "Developer"
                   / "SDKs" / "MacOSX.sdk")
            if parent.name == "Developer" and sdk.is_dir():
                # A Mac can carry a newer Command Line Tools SDK than its
                # Xcode compiler supports. The compiler's own SDK always
                # matches it, which xcrun doesn't promise on such a Mac.
                args += ["-sdk", str(sdk)]
                break
        args += [str(s) for s in sources if str(s).endswith(".swift")]
        args += ["-o", str(target)]
        for framework in frameworks:
            args += ["-framework", framework]
        done = subprocess.run(args, capture_output=True, text=True, timeout=180)
        if done.returncode != 0:
            raise BridgeError(
                "swiftc couldn't compile the Muse helper. Install Xcode "
                "Command Line Tools with `xcode-select --install`, then "
                "run `make muse` again")
        if output.endswith("Contents/MacOS/MusePair"):
            app = work / "Muse Pair.app"
            shutil.copyfile(NATIVE / "Info.plist",
                            app / "Contents" / "Info.plist")
            signed = subprocess.run(
                ["codesign", "--force", "--sign", "-", str(app)],
                capture_output=True, text=True, timeout=60)
            if signed.returncode != 0:
                raise BridgeError("macOS wouldn't sign the Bluetooth helper")
        try:
            os.replace(work, destination)
        except OSError:
            if not os.access(made, os.X_OK):
                raise
        return made
    finally:
        shutil.rmtree(work, ignore_errors=True)


def build_crypto_helper(config, say=lambda text: None):
    return _compile_swift(config, [NATIVE / "CryptoHelper.swift"],
                          "CryptoHelper", say=say)


def build_pairing_helper(config, say=lambda text: None):
    return _compile_swift(
        config, [NATIVE / "PairingHelper.swift", NATIVE / "Info.plist"],
        "Muse Pair.app/Contents/MacOS/MusePair",
        frameworks=("AppKit", "CoreBluetooth"), say=say)


class Crypto:
    def __init__(self, config=None, executable=None):
        self.config = config or Config()
        self.executable = executable
        self.process = None
        self.lock = threading.Lock()

    def close(self):
        with self.lock:
            if self.process is not None:
                with contextlib.suppress(OSError):
                    self.process.stdin.close()
                self.process.terminate()
                with contextlib.suppress(subprocess.TimeoutExpired):
                    self.process.wait(timeout=5)
                with contextlib.suppress(OSError):
                    self.process.stdout.close()
                self.process = None

    def call(self, operation, **fields):
        with self.lock:
            if self.process is None or self.process.poll() is not None:
                executable = self.executable or build_crypto_helper(self.config)
                self.process = subprocess.Popen(
                    [str(executable)], stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            request = {"op": operation}
            for key, value in fields.items():
                if value is not None:
                    request[key] = base64.b64encode(value).decode()
            try:
                self.process.stdin.write(
                    json.dumps(request).encode() + b"\n")
                self.process.stdin.flush()
                line = self.process.stdout.readline()
                answer = json.loads(line)
            except (OSError, ValueError):
                self.process = None
                raise ProtocolError("the macOS crypto helper stopped")
            if not answer.get("ok"):
                raise ProtocolError("Muse sent key material macOS refused")
            return {key: base64.b64decode(value)
                    for key, value in answer.items() if key != "ok"}

    def x25519(self, private=None):
        held = self.call("x25519_keypair", private=private)
        return held["private"], held["public"]

    def p256(self, private=None):
        held = self.call("p256_keypair", private=private)
        return held["private"], held["public"]

    def dh(self, kind, private, public):
        return self.call(kind + "_dh", private=private, public=public)["shared"]

    def aes(self, encrypt, key, nonce, data, aad=b""):
        return self.call("aes_encrypt" if encrypt else "aes_decrypt",
                         key=key, nonce=nonce, data=data, aad=aad)["data"]


def _hash(*parts):
    held = hashlib.sha256()
    for part in parts:
        held.update(part)
    return held.digest()


def _hmac(key, data):
    return hmac.new(key, data, hashlib.sha256).digest()


def _hkdf_two(key, data):
    temp = _hmac(key, data)
    first = _hmac(temp, b"\x01")
    return first, _hmac(temp, first + b"\x02")


def _hkdf(secret, salt, info, length=32):
    temp = _hmac(salt, secret)
    out, held, counter = b"", b"", 1
    while len(out) < length:
        held = _hmac(temp, held + info + bytes([counter]))
        out += held
        counter += 1
    return out[:length]


# --- Noise XX and the service framing --------------------------------------


class CipherState:
    def __init__(self, crypto, key=None):
        self.crypto, self.key, self.nonce, self.dead = crypto, key, 0, False

    def _nonce(self):
        if self.dead or self.nonce >= 1 << 64:
            raise ProtocolError("the Noise cipher is finished")
        held = struct.pack("!IQ", 0, self.nonce)
        self.nonce += 1
        return held

    def encrypt(self, data, aad=b""):
        if self.dead:
            raise ProtocolError("the Noise cipher is finished")
        if not self.key:
            return data
        try:
            return self.crypto.aes(True, self.key, self._nonce(), data, aad)
        except BaseException:
            self.dead = True
            raise

    def decrypt(self, data, aad=b""):
        if self.dead:
            raise ProtocolError("the Noise cipher is finished")
        if not self.key:
            return data
        try:
            return self.crypto.aes(False, self.key, self._nonce(), data, aad)
        except BaseException:
            self.dead = True
            raise ProtocolError("Noise authentication failed")


class NoiseInitiator:
    """Noise_XX_25519_AESGCM_SHA256, the handshake the SDK documents."""

    def __init__(self, crypto, ephemeral=None, static=None):
        self.crypto = crypto
        self.fixed = (ephemeral, static)
        name = b"Noise_XX_25519_AESGCM_SHA256"
        self.h = name + b"\x00" * (32 - len(name))
        self.ck = self.h
        self.cipher = CipherState(crypto)
        self.phase = "new"
        self.ephemeral = self.remote_ephemeral = None
        self._mix_hash(b"")

    def _mix_hash(self, data):
        self.h = _hash(self.h, data)

    def _mix_key(self, data):
        self.ck, key = _hkdf_two(self.ck, data)
        self.cipher = CipherState(self.crypto, key)

    def _encrypt(self, data):
        held = self.cipher.encrypt(data, self.h)
        self._mix_hash(held)
        return held

    def _decrypt(self, data):
        held = self.cipher.decrypt(data, self.h)
        self._mix_hash(data)
        return held

    def message1(self):
        if self.phase != "new":
            raise ProtocolError("the Noise handshake is out of order")
        self.ephemeral = self.crypto.x25519(self.fixed[0])
        self._mix_hash(self.ephemeral[1])
        self._encrypt(b"")
        self.phase = "message1"
        return self.ephemeral[1]

    def receive_message2(self, message):
        if self.phase != "message1" or len(message) < 96:
            raise ProtocolError("Muse sent a short Noise handshake")
        self.phase = "dead"
        self.remote_ephemeral = message[:32]
        self._mix_hash(self.remote_ephemeral)
        self._mix_key(self.crypto.dh(
            "x25519", self.ephemeral[0], self.remote_ephemeral))
        remote_static = self._decrypt(message[32:80])
        self._mix_key(self.crypto.dh(
            "x25519", self.ephemeral[0], remote_static))
        self._decrypt(message[80:])
        self.phase = "message2"

    def finish(self):
        if self.phase != "message2":
            raise ProtocolError("the Noise handshake is out of order")
        self.phase = "dead"
        local = self.crypto.x25519(self.fixed[1])
        encrypted = self._encrypt(local[1])
        self._mix_key(self.crypto.dh(
            "x25519", local[0], self.remote_ephemeral))
        message = encrypted + self._encrypt(b"")
        send, receive = _hkdf_two(self.ck, b"")
        self.phase = "done"
        return (message, CipherState(self.crypto, send),
                CipherState(self.crypto, receive))


def _varint(value):
    value = int(value)
    if not 0 <= value <= (1 << 64) - 1:
        raise ProtocolError("a protocol integer doesn't fit")
    out = bytearray()
    while value >= 128:
        out.append((value & 127) | 128)
        value >>= 7
    out.append(value)
    return bytes(out)


def _field_int(field, value):
    return _varint(field * 8) + _varint(value)


def _field_bytes(field, value):
    if isinstance(value, str):
        value = value.encode()
    return _varint(field * 8 + 2) + _varint(len(value)) + value


def _fields(data):
    out, at = {}, 0

    def read():
        nonlocal at
        value = 0
        for index in range(10):
            if at >= len(data):
                raise ProtocolError("Muse sent a truncated protocol message")
            byte = data[at]
            at += 1
            if index == 9 and byte > 1:
                break
            value |= (byte & 127) << (index * 7)
            if not byte & 128:
                return value
        raise ProtocolError("Muse sent an invalid protocol integer")

    while at < len(data):
        key = read()
        field, wire = key >> 3, key & 7
        if field < 1 or field > 0x1fffffff or 19000 <= field <= 19999:
            raise ProtocolError("Muse sent an invalid protocol field")
        if wire == 0:
            value = read()
        elif wire in (1, 2, 5):
            size = read() if wire == 2 else (8 if wire == 1 else 4)
            if size > len(data) - at:
                raise ProtocolError("Muse sent a truncated protocol field")
            value = data[at:at + size]
            at += size
            if wire != 2:
                continue
        else:
            raise ProtocolError("Muse sent an unsupported protocol field")
        out.setdefault(field, []).append(value)
    return out


def _get_bytes(held, field):
    values = held.get(field)
    if not values:
        return b""
    if not isinstance(values[-1], bytes):
        raise ProtocolError("Muse sent the wrong protocol field shape")
    return values[-1]


def _get_int(held, field, fallback=0):
    values = held.get(field)
    if not values:
        return fallback
    if not isinstance(values[-1], int):
        raise ProtocolError("Muse sent the wrong protocol field shape")
    return values[-1]


def _service_envelope(frame, service=0):
    # ServiceRequest: the daemon is service 0 and protobuf leaves a default
    # out; the Gadget API is service 6, which is where control lives.
    return ((_field_int(1, service) if service else b"")
            + _field_bytes(2, frame))


def request_frame(stream, method, path, body=b"", headers=None, end=True,
                  service=0):
    request = _field_bytes(1, method) + _field_bytes(2, path)
    for key, value in (headers or {}).items():
        request += _field_bytes(
            3, _field_bytes(1, key) + _field_bytes(2, value))
    request += _field_bytes(4, body) + _field_int(5, int(bool(end)))
    return _service_envelope(
        _field_int(1, stream) + _field_bytes(2, request), service)


def body_chunk_frame(stream, body, end, service=0):
    chunk = _field_bytes(1, body) + _field_int(2, int(bool(end)))
    return _service_envelope(
        _field_int(1, stream) + _field_bytes(4, chunk), service)


def reset_frame(stream, service=0):
    return _service_envelope(
        _field_int(1, stream) + _field_bytes(5, _field_int(1, 1)), service)


def response_frame(data):
    envelope = _fields(data)
    frame = _fields(_get_bytes(envelope, 1))
    stream = _get_int(frame, 1)
    if stream < 1:
        raise ProtocolError("Muse sent a stream with no id")
    kinds = [kind for kind in (2, 3, 4, 5) if kind in frame]
    if len(kinds) != 1:
        raise ProtocolError("Muse sent an ambiguous service frame")
    if kinds[0] == 3:
        response = _fields(_get_bytes(frame, 3))
        status = _get_int(response, 1)
        if not 100 <= status <= 599:
            raise ProtocolError("Muse sent an invalid HTTP status")
        headers = {}
        for raw in response.get(2, []):
            if isinstance(raw, bytes):
                held = _fields(raw)
                key = _get_bytes(held, 1).decode("utf-8", "replace").lower()
                if key:
                    headers[key] = _get_bytes(held, 2).decode(
                        "utf-8", "replace")
        return {"stream": stream, "kind": "response", "status": status,
                "headers": headers, "body": _get_bytes(response, 3),
                "end": bool(_get_int(response, 4))}
    if kinds[0] == 4:
        chunk = _fields(_get_bytes(frame, 4))
        return {"stream": stream, "kind": "chunk",
                "body": _get_bytes(chunk, 1),
                "end": bool(_get_int(chunk, 2))}
    if kinds[0] == 5:
        return {"stream": stream, "kind": "reset", "body": b"", "end": True}
    raise ProtocolError("Muse sent a request where an answer belongs")


MAX_CHUNK = 65489


def frame_chunks(data, ident=None):
    ident = secrets.randbits(64) if ident is None else ident
    total = max(1, (len(data) + MAX_CHUNK - 1) // MAX_CHUNK)
    if total > 256:
        raise ProtocolError("a Noise message is too large")
    return [_field_int(1, ident) + _field_int(2, index)
            + _field_int(3, total)
            + _field_bytes(4, data[index * MAX_CHUNK:(index + 1) * MAX_CHUNK])
            for index in range(total)]


class FrameAssembler:
    def __init__(self):
        self.pending, self.dead = {}, False

    def decode(self, data):
        if self.dead:
            raise ProtocolError("the Noise decoder is finished")
        try:
            held = _fields(data)
            ident, index = _get_int(held, 1), _get_int(held, 2)
            total, payload = _get_int(held, 3, 1), _get_bytes(held, 4)
            if (not 1 <= total <= 256 or not 0 <= index < total
                    or len(payload) > MAX_CHUNK):
                raise ProtocolError("Muse sent an invalid Noise chunk")
            now = time.monotonic()
            self.pending = {key: value for key, value in self.pending.items()
                            if now - value[2] <= 60}
            assembly = self.pending.get(ident)
            if assembly is None:
                if len(self.pending) >= 16:
                    raise ProtocolError("too many unfinished Noise messages")
                assembly = (total, {}, now)
                self.pending[ident] = assembly
            if assembly[0] != total or index in assembly[1]:
                raise ProtocolError("Muse sent inconsistent Noise chunks")
            assembly[1][index] = payload
            if len(assembly[1]) != total:
                return None
            del self.pending[ident]
            return b"".join(assembly[1][i] for i in range(total))
        except BaseException:
            self.dead, self.pending = True, {}
            raise


# --- A WebSocket client, because the standard library hasn't got one ------


class WebSocket:
    def __init__(self, url, token=None, timeout=20):
        parts = urllib.parse.urlparse(url)
        if parts.scheme not in ("ws", "wss") or not parts.hostname:
            raise BridgeError("Muse named a connection address this bridge "
                              "doesn't speak")
        self.buffer = b""
        self.send_lock = threading.Lock()
        self.closed = False
        port = parts.port or (443 if parts.scheme == "wss" else 80)
        raw = socket.create_connection((parts.hostname, port), timeout=timeout)
        if parts.scheme == "wss":
            raw = ssl.create_default_context().wrap_socket(
                raw, server_hostname=parts.hostname)
        self.sock = raw
        self.sock.settimeout(timeout)
        key = base64.b64encode(secrets.token_bytes(16)).decode()
        path = parts.path or "/"
        if parts.query:
            path += "?" + parts.query
        lines = ["GET %s HTTP/1.1" % path, "Host: %s" % parts.netloc,
                 "Upgrade: websocket", "Connection: Upgrade",
                 "Sec-WebSocket-Key: %s" % key,
                 "Sec-WebSocket-Version: 13",
                 "User-Agent: %s" % USER_AGENT]
        if token:
            lines.append("Authorization: Bearer %s" % token)
        self.sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            piece = self.sock.recv(4096)
            if not piece:
                raise BridgeError("Muse closed the connection while it opened")
            head += piece
            if len(head) > 65536:
                raise BridgeError("Muse sent an oversized connection answer")
        status, _, self.buffer = head.partition(b"\r\n\r\n")
        first = status.split(b"\r\n")[0].decode("latin1", "replace")
        found = re.search(r"\s(\d{3})(?:\s|\Z)", first)
        code = int(found.group(1)) if found else 0
        if code != 101:
            with contextlib.suppress(OSError):
                self.sock.close()
            raise HttpStatus(code or 0, parts.path or "/v1/noise")
        # A reply can take minutes. The ping thread is what notices a dead
        # line; a short socket clock here would cut healthy turns instead.
        self.sock.settimeout(None)

    def close(self):
        if not self.closed:
            with contextlib.suppress(OSError, BridgeError):
                self.send(b"", opcode=0x8)
        self.closed = True
        with contextlib.suppress(OSError):
            self.sock.shutdown(socket.SHUT_RDWR)
        with contextlib.suppress(OSError):
            self.sock.close()

    def _read(self, count):
        while len(self.buffer) < count:
            piece = self.sock.recv(max(65536, count - len(self.buffer)))
            if not piece:
                raise BridgeError("Muse closed the connection")
            self.buffer += piece
        held, self.buffer = self.buffer[:count], self.buffer[count:]
        return held

    def send(self, payload, opcode=0x2):
        head = bytearray([0x80 | opcode])
        mask = secrets.token_bytes(4)
        if len(payload) < 126:
            head.append(0x80 | len(payload))
        elif len(payload) < 65536:
            head.append(0x80 | 126)
            head += struct.pack("!H", len(payload))
        else:
            head.append(0x80 | 127)
            head += struct.pack("!Q", len(payload))
        head += mask
        masked = bytes(byte ^ mask[i % 4] for i, byte in enumerate(payload))
        with self.send_lock:
            if self.closed:
                raise BridgeError("Muse isn't connected")
            self.sock.sendall(bytes(head) + masked)

    def receive(self):
        message, kind = b"", None
        while True:
            first, second = self._read(2)
            finished, opcode = bool(first & 0x80), first & 0x0F
            length = second & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._read(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._read(8))[0]
            if length > 4 * 1024 * 1024:
                raise ProtocolError("Muse sent an oversized WebSocket frame")
            mask = self._read(4) if second & 0x80 else None
            payload = self._read(length) if length else b""
            if mask:
                payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
            if opcode == 0x8:
                raise BridgeError("Muse closed the connection")
            if opcode == 0x9:
                with contextlib.suppress(OSError, BridgeError):
                    self.send(payload, opcode=0xA)
                continue
            if opcode == 0xA:
                continue
            if opcode:
                kind = opcode
            message += payload
            if len(message) > 4 * 1024 * 1024:
                raise ProtocolError("Muse sent an oversized WebSocket message")
            if finished:
                if kind != 0x2:
                    raise ProtocolError("Muse sent text on the Noise connection")
                return message


# --- The paired account -----------------------------------------------------


def identity_from_mac(mac, node_id=None):
    if not re.fullmatch(r"[0-9a-f]{2}(:[0-9a-f]{2}){5}", mac or ""):
        raise BridgeError("the Muse pairing identity isn't readable")
    suffix = mac.replace(":", "")[-6:]
    # A new pairing offers gadget-xxxxxx, as every current SDK build does.
    # homelink- belongs to Muse's own Home Link product, and presenting it
    # with community pairing fields asks the phone to judge a Mac as that
    # product. A stored id is different: the tokens were issued for it, so
    # load_credentials passes that id back in and nothing gets renamed.
    return {"mac": mac, "node_id": node_id or "gadget-" + suffix,
            "device_id": "hatch-link:" + mac,
            "name": "MuseGadget" + suffix.upper()}


def new_identity():
    raw = bytearray(secrets.token_bytes(6))
    raw[0] = (raw[0] & 0xFC) | 2
    return identity_from_mac(":".join("%02x" % b for b in raw))


def load_credentials(directory):
    try:
        pairing = _json_file(directory / "pairing.json")
        identity = _json_file(directory / "identity.json")
    except (OSError, ValueError):
        return None
    stored = pairing.get("node_id")
    if not (isinstance(stored, str)
            and re.fullmatch(r"(?:gadget|homelink)-[0-9a-f]{6}", stored)):
        # A pairing made before ids were stored was issued for the old
        # homelink- id. Guessing gadget- here would break its token refresh.
        mac = identity.get("mac") or ""
        stored = "homelink-" + mac.replace(":", "")[-6:]
    who = identity_from_mac(identity.get("mac"), stored)
    sdk = ""
    with contextlib.suppress(OSError):
        sdk = (directory / "sdk_token").read_text(encoding="utf-8").strip()
    return {
        "access_token": _required(pairing, "access_token", "an access token"),
        "refresh_token": _required(pairing, "refresh_token", "a refresh token"),
        "device_id": who["node_id"], "identity": who, "sdk_token": sdk,
        "sdk_token_hint": pairing.get("sdk_token_hint") or "",
        "api_url": pairing.get("api_url_v2") or "",
        "noise_host": pairing.get("noise_host") or "",
        "preferred_vm_id": pairing.get("preferred_vm_id") or "",
        "saved_at": pairing.get("access_token_saved_at") or 0,
        "pairing": pairing,
    }


def save_credentials(directory, credentials):
    previous = {}
    with contextlib.suppress(OSError, ValueError):
        previous = _json_file(directory / "pairing.json")
    held = dict(previous)
    held.update({
        "access_token": credentials["access_token"],
        "refresh_token": credentials["refresh_token"],
        "token_type": "device",
        "node_id": credentials["device_id"],
        "api_url_v2": credentials.get("api_url") or "",
        "noise_host": credentials.get("noise_host") or "",
        "access_token_saved_at": int(
            credentials.get("saved_at") or time.time())})
    if credentials.get("sdk_token_hint"):
        held["sdk_token_hint"] = credentials["sdk_token_hint"]
    if credentials.get("preferred_vm_id"):
        held["preferred_vm_id"] = credentials["preferred_vm_id"]
    write_private(directory / "pairing.json", held)


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


class Account:
    """Token refresh and VM lookup, with rotation treated as one-way.

    A refresh whose answer gets lost may still have consumed the token, so
    the journal records the attempt before the request goes and holds the
    same token back for five minutes. Presenting it again at once is how a
    healthy pairing turns into another Bluetooth trip.
    """

    def __init__(self, config, credentials=None, opener=None):
        self.config = config
        self.directory = gadget_dir(config)
        self.credentials = credentials or load_credentials(self.directory)
        if not self.credentials:
            raise BridgeError("this Mac isn't paired with Muse yet")
        self.opener = opener or urllib.request.build_opener(_NoRedirect())
        self.refresh_lock = threading.Lock()

    @property
    def root(self):
        named = self.config.env.get("HANABI_MUSE_GADGET_API_URL")
        if named:
            return named.rstrip("/")
        saved = (self.credentials.get("api_url") or "").rstrip("/")
        # Pairing names the server, so only the SDK's own list is dialled.
        # Another name under the same domain isn't Muse's API.
        return saved if saved in API_URLS else API_URLS[0]

    @property
    def noise_host(self):
        saved = self.credentials.get("noise_host") or ""
        return saved if saved == NOISE_HOST else NOISE_HOST

    def _request(self, path, token, body=None, timeout=15):
        request = urllib.request.Request(
            self.root + path,
            data=None if body is None else json.dumps(body).encode(),
            method="GET" if body is None else "POST",
            headers={"Authorization": "Bearer " + token,
                     "X-API-Version": "1.0.0", "User-Agent": USER_AGENT,
                     "Content-Type": "application/json"})
        try:
            with self.opener.open(request, timeout=timeout) as answer:
                return answer.status, answer.read(1024 * 1024)
        except urllib.error.HTTPError as error:
            return error.code, b""
        except (OSError, urllib.error.URLError):
            raise BridgeError("Muse's account service didn't answer")

    def _call(self, path, token, body=None):
        status, raw = self._request(path, token, body)
        if not 200 <= status < 300:
            raise HttpStatus(status, path)
        try:
            held = json.loads(raw)
        except ValueError:
            raise ProtocolError("Muse's account service sent unreadable JSON")
        if not isinstance(held, dict):
            raise ProtocolError("Muse's account service sent the wrong shape")
        return held

    def refresh(self):
        with self.refresh_lock:
            previous = dict(self.credentials)
            raw = previous["refresh_token"].split(":")[-1]
            fingerprint = hashlib.sha256(raw.encode()).hexdigest()
            journal = self.directory / ".muse-client-rotation.json"
            attempt = str(uuid.uuid4())
            interrupted = False
            with pair_lock(self.directory, wait=2):
                current = load_credentials(self.directory)
                # A test or an explicitly supplied pairing may not be on
                # disk. When it is, another process changing it wins.
                if current and (current["refresh_token"] != previous["refresh_token"]
                                or current["access_token"] != previous["access_token"]):
                    self.credentials = current
                    return current
                held = {}
                with contextlib.suppress(OSError, ValueError):
                    held = _json_file(journal)
                interrupted = held.get("fingerprint") == fingerprint
                if (interrupted and isinstance(held.get("started"), (int, float))
                        and time.time() * 1000 - held["started"]
                        < REFRESH_HOLD_SECONDS * 1000):
                    raise RefreshDeferred(
                        "an earlier Muse token refresh may still be landing; "
                        "try again in a few minutes")
                write_private(journal, {
                    "fingerprint": fingerprint, "attempt": attempt,
                    "started": int(time.time() * 1000)})
            body = {"device_id": previous["device_id"]}
            if previous.get("sdk_token"):
                body["sdk_token"] = previous["sdk_token"]
            try:
                held = self._call("/device_token/refresh",
                                  "hatch_refresh:" + raw, body)
            except BaseException as error:
                uncertain = (not isinstance(error, HttpStatus)
                             or (error.status >= 500 and error.status != 503))
                if not interrupted and not uncertain:
                    with contextlib.suppress(BridgeError, OSError):
                        with pair_lock(self.directory, wait=2):
                            if _json_file(journal).get("attempt") == attempt:
                                journal.unlink()
                raise
            data = held.get("payload") if isinstance(held.get("payload"), dict) else held
            nxt = dict(previous)
            nxt["access_token"] = _required(data, "access_token", "a refreshed token")
            nxt["refresh_token"] = _required(data, "refresh_token", "a refreshed token")
            nxt["saved_at"] = int(time.time())
            with pair_lock(self.directory, wait=2):
                current = load_credentials(self.directory)
                if current and current["refresh_token"] != previous["refresh_token"]:
                    raise BridgeError("the Muse pairing changed during refresh")
                if _json_file(journal).get("attempt") != attempt:
                    raise BridgeError("another Muse token refresh took over")
                save_credentials(self.directory, nxt)
                with contextlib.suppress(OSError):
                    journal.unlink()
            self.credentials = nxt
            return nxt

    def list_vms(self, refresh_if_old=True):
        saved = self.credentials.get("saved_at") or 0
        if (refresh_if_old and saved and time.time() - saved >= 10800
                and self.credentials.get("refresh_token")):
            with contextlib.suppress(RefreshDeferred):
                self.refresh()
        try:
            held = self._call("/fetch_vms", self.credentials["access_token"])
        except HttpStatus as error:
            if error.status != 401 or not self.credentials.get("refresh_token"):
                raise BridgeError(
                    "Muse refused the paired device (HTTP %d). If you "
                    "removed it in the phone app, pair again with "
                    "`make muse-pair`" % error.status)
            self.refresh()
            held = self._call("/fetch_vms", self.credentials["access_token"])
        rows = held.get("vm_list")
        if not isinstance(rows, list):
            raise ProtocolError("Muse's VM list hasn't got a vm_list")
        out = []
        for row in rows:
            if not isinstance(row, dict):
                continue
            ident = row.get("vm_id")
            url = row.get("vm_ws_url") or row.get("vm_url") or ""
            if not isinstance(ident, str) or not ident:
                label = urllib.parse.urlparse(url).hostname or ""
                ident = label.split(".")[0] if "." in label else ""
            token = row.get("vm_auth_token")
            if ident and isinstance(token, str) and token and url:
                out.append({"id": ident, "name": row.get("vm_name") or "",
                            "url": url, "auth_token": token,
                            "default": row.get("default") is True,
                            "state": row.get("vm_state") or ""})
        return out

    def wake(self, vm_id):
        with contextlib.suppress(BridgeError):
            return self._request("/vm/wake", self.credentials["access_token"],
                                 {"vm_id": vm_id}, timeout=10)[0]
        return None

    def choose_vm(self):
        vms = self.list_vms()
        if not vms:
            raise BridgeError("Muse hasn't got a machine for this pairing yet")
        preferred = self.credentials.get("preferred_vm_id")
        return (next((v for v in vms if v["id"] == preferred), None)
                or next((v for v in vms if v["default"]), None) or vms[0])


# --- One multiplexed connection to the Muse machine ------------------------


class _Stream:
    def __init__(self, service=0):
        self.service = service
        self.status = None
        self.headers = {}
        self.chunks = queue.Queue()
        self.error = None
        self.ended = False
        self.ready = threading.Event()


class NoiseConnection:
    def __init__(self, crypto, socket_):
        self.crypto, self.ws = crypto, socket_
        self.send_cipher = self.receive_cipher = None
        self.assembler = FrameAssembler()
        self.streams = {}
        self.lock = threading.Lock()
        self.send_lock = threading.Lock()
        self.next_id = 1
        self.dead = False
        self.registered = threading.Event()
        self.control_id = None
        self.register_id = ""
        self.control_buffer = b""
        self.unpaired = False

    @classmethod
    def connect(cls, crypto, url, token):
        connection = cls(crypto, WebSocket(url, token))
        handshake = NoiseInitiator(crypto)
        try:
            connection.ws.sock.settimeout(20)
            connection.ws.send(handshake.message1())
            handshake.receive_message2(connection.ws.receive())
            message, send, receive = handshake.finish()
            connection.send_cipher, connection.receive_cipher = send, receive
            connection.ws.send(message)
            connection.ws.sock.settimeout(None)
        except BaseException:
            connection.ws.close()
            raise
        threading.Thread(target=connection._read_loop, daemon=True).start()
        threading.Thread(target=connection._heartbeat, daemon=True).start()
        return connection

    def _heartbeat(self):
        while not self.dead:
            time.sleep(20)
            if self.dead:
                return
            try:
                self.ws.send(b"hanabi", opcode=0x9)
                if self.control_id and not self.registered.is_set():
                    pass
                elif self.control_id:
                    self._send_control(None)
            except (OSError, BridgeError):
                self.fail(BridgeError("the Muse connection went quiet"))
                return

    def fail(self, error):
        with self.lock:
            if self.dead:
                return
            self.dead = True
            streams, self.streams = list(self.streams.values()), {}
        for stream in streams:
            stream.error = stream.error or error
            stream.ended = True
            stream.ready.set()
            stream.chunks.put(None)
        self.ws.close()

    def close(self):
        self.fail(BridgeError("the Muse connection closed"))

    def _read_loop(self):
        try:
            while not self.dead:
                plain = self.assembler.decode(
                    self.receive_cipher.decrypt(self.ws.receive()))
                if plain is None:
                    continue
                frame = response_frame(plain)
                if frame["stream"] == self.control_id:
                    self._control(frame)
                    continue
                with self.lock:
                    stream = self.streams.get(frame["stream"])
                if stream is None:
                    continue  # a cancelled stream can still have frames out
                if frame["kind"] == "reset":
                    self._finish(frame["stream"],
                                 BridgeError("Muse reset the request"))
                    continue
                if frame["kind"] == "response":
                    if stream.status is not None:
                        raise ProtocolError("Muse sent response headers twice")
                    stream.status, stream.headers = frame["status"], frame["headers"]
                    stream.ready.set()
                elif stream.status is None:
                    raise ProtocolError("Muse sent a body before its headers")
                if frame["body"]:
                    stream.chunks.put(frame["body"])
                if frame["end"]:
                    self._finish(frame["stream"])
        except BaseException as error:
            self.fail(error if isinstance(error, BridgeError)
                      else BridgeError("the Muse connection failed"))

    def _finish(self, stream_id, error=None):
        with self.lock:
            stream = self.streams.pop(stream_id, None)
        if stream is None:
            return
        if error and stream.error is None:
            stream.error = error
        if stream.status is None and stream.error is None:
            stream.error = ProtocolError("Muse ended a response before its headers")
        stream.ended = True
        stream.ready.set()
        stream.chunks.put(None)

    def _transmit(self, data):
        # Encryption advances the nonce, so encrypting and sending belong
        # under one lock. A send that fails halfway poisons the connection
        # rather than risking a reused nonce on the next frame.
        with self.send_lock:
            if self.dead:
                raise BridgeError("Muse isn't connected")
            try:
                for chunk in frame_chunks(data):
                    self.ws.send(self.send_cipher.encrypt(chunk))
            except BaseException as error:
                self.fail(BridgeError("sending to Muse failed"))
                raise BridgeError("sending to Muse failed") from error

    def open(self, method, path, body=b"", headers=None, service=0,
             timeout=20, end=True):
        if isinstance(body, (dict, list)):
            body = json.dumps(body).encode()
        if len(body) > 4 * 1024 * 1024:
            raise BridgeError("that message is too large for Muse's Gadget "
                              "connection")
        with self.lock:
            if self.dead:
                raise BridgeError("Muse isn't connected")
            if len(self.streams) >= 64:
                raise BridgeError("too many Muse requests are already open")
            stream_id, self.next_id = self.next_id, self.next_id + 1
            stream = _Stream(service)
            self.streams[stream_id] = stream
        held = {"x-request-id": str(uuid.uuid4()), "x-app-id": "hatch-web"}
        held.update(headers or {})
        chunked = len(body) > 64 * 1024
        try:
            self._transmit(request_frame(
                stream_id, method, path, b"" if chunked else body, held,
                end=end and not chunked, service=service))
            if chunked:
                for at in range(0, len(body), 16 * 1024):
                    piece = body[at:at + 16 * 1024]
                    self._transmit(body_chunk_frame(
                        stream_id, piece,
                        end and at + len(piece) == len(body), service))
        except BaseException:
            self._finish(stream_id, BridgeError("sending to Muse failed"))
            raise
        if timeout is not None and not stream.ready.wait(timeout):
            self.cancel(stream_id)
            raise BridgeError("Muse didn't answer %s in time" % path)
        if stream.error is not None and stream.status is None:
            raise stream.error
        return stream_id, stream

    def cancel(self, stream_id):
        with self.lock:
            stream = self.streams.get(stream_id)
        if stream is None:
            return
        self._finish(stream_id, BridgeError("the request was cancelled"))
        with contextlib.suppress(BridgeError):
            self._transmit(reset_frame(stream_id, stream.service))

    def request(self, method, path, body=b"", headers=None, service=0,
                timeout=60, limit=MAX_RESPONSE_BYTES):
        stream_id, stream = self.open(
            method, path, body, headers, service,
            timeout=min(timeout, 20))
        data, deadline = b"", time.monotonic() + timeout
        try:
            while True:
                left = deadline - time.monotonic()
                if left <= 0:
                    raise BridgeError("Muse didn't finish %s in time" % path)
                try:
                    chunk = stream.chunks.get(timeout=left)
                except queue.Empty:
                    raise BridgeError("Muse didn't finish %s in time" % path)
                if chunk is None:
                    break
                data += chunk
                if len(data) > limit:
                    raise ProtocolError("Muse's answer is larger than this "
                                        "bridge will hold")
            if stream.error is not None:
                raise stream.error
            return stream.status, stream.headers, data
        finally:
            self.cancel(stream_id)

    # The Gadget control stream. Chat doesn't strictly need it, which the
    # macOS client proved, but registering is what lets Muse attribute a
    # turn to this Mac. A refusal here therefore stays nonfatal: losing
    # attribution shouldn't cost the reader their conversations.

    def _send_control(self, message):
        raw = b"" if message is None else json.dumps(
            message, separators=(",", ":")).encode()
        self._transmit(body_chunk_frame(
            self.control_id, struct.pack("<I", len(raw)) + raw, False,
            service=6))

    def register(self, node_id):
        with self.lock:
            stream_id, self.next_id = self.next_id, self.next_id + 1
            self.control_id = stream_id
        self.register_id = str(uuid.uuid4())
        self._transmit(request_frame(
            stream_id, "POST", "/api/gadget/control", b"", {}, end=False,
            service=6))
        guide = {"description": "This device's usage guide (Markdown).",
                 "required": {}, "optional": {}}
        self._send_control({
            "type": "req", "id": self.register_id, "method": "link.register",
            "params": {
                "node_id": node_id, "display_name": "Hanabi",
                "platform": "macos", "version": "1.0.0",
                "device_family": "gadget", "model_id": "hanabi-mac",
                "metadata": {"model_name": "Hanabi on Mac"},
                "is_wakeup_supported": False,
                "commands_v2": {"device.guide": guide}}})

    def _control(self, frame):
        if frame["kind"] == "reset":
            self.control_id = None
            return
        if frame["kind"] == "response" and not 200 <= frame["status"] < 300:
            self.control_id = None
            return
        self.control_buffer += frame["body"]
        if len(self.control_buffer) > 4 * 1024 * 1024:
            self.control_id, self.control_buffer = None, b""
            return
        while len(self.control_buffer) >= 4:
            length = struct.unpack_from("<I", self.control_buffer)[0]
            if length > 4 * 1024 * 1024:
                self.control_id, self.control_buffer = None, b""
                return
            if len(self.control_buffer) < 4 + length:
                break
            raw = self.control_buffer[4:4 + length]
            self.control_buffer = self.control_buffer[4 + length:]
            if not raw:
                continue
            try:
                message = json.loads(raw)
            except ValueError:
                continue
            if not isinstance(message, dict):
                continue
            if (message.get("id") == self.register_id
                    and message.get("method") is None):
                if not message.get("error") and message.get("ok") is not False:
                    self.registered.set()
            elif message.get("event") in ("link.unpaired", "node.unpaired"):
                self.unpaired = True
                self.fail(BridgeError(
                    "Muse removed this Mac as a device; run `make muse-pair` "
                    "to pair it again"))
                return
            elif message.get("method") == "link.invoke":
                # Hanabi registers no shell, files or controls. Its one
                # command describes itself, and anything else gets a plain
                # refusal rather than a command runner nobody asked for.
                if message.get("command") == "device.guide":
                    result = {"ok": True, "payload": {
                        "format": "markdown",
                        "guide": "# Hanabi\n\nA native Mac chat app. The "
                                 "owner types here and reads replies here; "
                                 "this device runs no commands.\n"}}
                else:
                    result = {"ok": False, "error": "unknown command"}
                with contextlib.suppress(BridgeError):
                    self._send_control(dict(
                        {"method": "link.result", "id": message.get("id")},
                        **result))
        if frame["end"]:
            self.control_id = None


# --- Pairing v5, over the CoreBluetooth helper ------------------------------


PAIR_LABEL = "hatch-link ble setup v1"


def _b64url(data):
    return base64.urlsafe_b64encode(data).decode().rstrip("=")


def _unb64url(value, limit=4096):
    if (not isinstance(value, str) or not value or len(value) > limit
            or len(value) % 4 == 1 or not re.fullmatch(r"[\w-]+", value)):
        raise ProtocolError("the phone sent invalid pairing encoding")
    return base64.urlsafe_b64decode(value + "=" * (-len(value) % 4))


def _pair_nonce(direction, counter):
    return bytes([direction]) + b"\x00\x00\x00" + struct.pack("!Q", counter)


class PairingSession:
    def __init__(self, crypto, identity, version="0.1.0", private=None,
                 nonce=None, now=None):
        self.crypto, self.identity, self.version = crypto, identity, version
        self.fixed, self.now = (private, nonce), now or time.monotonic
        self.reset()

    def reset(self):
        self.rx = self.tx = None
        self.session_id, self.received, self.sent = "", 0, 0
        self.phase, self.deadline = "idle", 0

    def _live(self):
        if self.phase == "idle" or self.now() > self.deadline:
            self.reset()
            raise ProtocolError("the pairing session expired")

    def info(self):
        return {"device_id": self.identity["device_id"],
                "mac": self.identity["mac"], "model": "hatch_link",
                "pairing_protocol": 5, "pairing_auth": "none",
                "pairing_auth_epoch": 0, "pairing_policy": "confirm_app"}

    def hello(self, command):
        self.reset()
        if (command.get("version") != 5
                or command.get("pairing_auth") != "none"
                or command.get("pairing_policy") != "confirm_app"):
            raise ProtocolError("the phone asked for pairing this Mac "
                                "doesn't speak")
        mobile_pub = _unb64url(command.get("mobile_pub"))
        mobile_nonce = _unb64url(command.get("mobile_nonce"))
        if len(mobile_pub) != 65 or mobile_pub[0] != 4 or len(mobile_nonce) != 16:
            raise ProtocolError("the phone sent invalid pairing keys")
        private, device_pub = self.crypto.p256(self.fixed[0])
        device_nonce = self.fixed[1] or secrets.token_bytes(16)
        transcript = "\n".join([
            "hatch-link-pairing-v5", "version=5", "initiator_role=mobile",
            "responder_role=link",
            "device_id=" + self.identity["device_id"],
            "node_id=" + self.identity["node_id"],
            "mac=" + self.identity["mac"], "model=hatch_link",
            "firmware_version=" + self.version,
            "selected_cipher_suite=p256-hkdf-sha256-aes-gcm-v1",
            "pairing_auth=none", "pairing_auth_epoch=0",
            "pairing_policy=confirm_app", "confirm_timeout_seconds=0",
            "mobile_pub=" + _b64url(mobile_pub),
            "device_pub=" + _b64url(device_pub),
            "mobile_nonce=" + _b64url(mobile_nonce),
            "device_nonce=" + _b64url(device_nonce)])
        transcript_hash = _hash(transcript.encode())
        shared = self.crypto.dh("p256", private, mobile_pub)
        secret = _hkdf(shared, _hash(mobile_nonce, device_nonce,
                                     transcript_hash),
                       PAIR_LABEL.encode(), 32)
        self.rx = _hmac(secret, b"mobile->device\x01")
        self.tx = _hmac(secret, b"device->mobile\x01")
        self.session_id = _b64url(_hash(
            b"hatch-link session id v1", transcript_hash, shared)[:16])
        self.received = self.sent = 0
        self.phase, self.deadline = "waiting", self.now() + 60
        held = {"type": "pairing_ready", "version": 5,
                "node_id": self.identity["node_id"],
                "firmware_version": self.version,
                "device_pub": _b64url(device_pub),
                "device_nonce": _b64url(device_nonce),
                "transcript_hash": _b64url(transcript_hash),
                "session_id": self.session_id}
        held.update(self.info())
        return held

    def decrypt(self, envelope):
        try:
            self._live()
            counter = envelope.get("counter")
            if (not isinstance(counter, str) or not counter.isdigit()
                    or len(counter) > 20 or int(counter) != self.received
                    or envelope.get("session_id") != self.session_id):
                raise ProtocolError("invalid pairing counter")
            ciphertext = _unb64url(envelope.get("ciphertext"), 16384)
            tag = _unb64url(envelope.get("tag"))
            if len(tag) != 16:
                raise ProtocolError("invalid pairing tag")
            plain = self.crypto.aes(
                False, self.rx, _pair_nonce(0, self.received),
                ciphertext + tag,
                ("%s|%s|m2d|%d" % (PAIR_LABEL, self.session_id,
                                   self.received)).encode())
            self.received += 1
            held = json.loads(plain.decode("utf-8"))
            if not isinstance(held, dict):
                raise ValueError
            return held
        except BaseException:
            self.reset()
            raise ProtocolError("pairing decryption failed")

    def confirm(self, command):
        self._live()
        if (self.phase != "waiting" or self.received != 1
                or command != {"action": "pairing_client_finished"}):
            self.reset()
            raise ProtocolError("the phone didn't confirm pairing cleanly")
        self.phase, self.deadline = "ready", self.now() + 120

    def assert_confirmed(self):
        self._live()
        if self.phase not in ("ready", "provisioning"):
            raise ProtocolError("pairing confirmation is required")

    def provision(self):
        self.assert_confirmed()
        self.phase, self.deadline = "provisioning", self.now() + 120

    def encrypt(self, value):
        self._live()
        counter, self.sent = self.sent, self.sent + 1
        sealed = self.crypto.aes(
            True, self.tx, _pair_nonce(1, counter),
            json.dumps(value, separators=(",", ":")).encode(),
            ("%s|%s|d2m|%d" % (PAIR_LABEL, self.session_id, counter)).encode())
        return {"type": "pairing_encrypted", "session_id": self.session_id,
                "counter": str(counter),
                "ciphertext": _b64url(sealed[:-16]),
                "tag": _b64url(sealed[-16:])}


def encode_packets(data):
    total = max(1, (len(data) + 16) // 17)
    if total > 255:
        raise ProtocolError("a pairing notification is too large")
    return [bytes([0xFE, i, total]) + data[i * 17:(i + 1) * 17]
            for i in range(total)]


class PacketAssembler:
    def __init__(self):
        self.reset()

    def reset(self):
        self.parts, self.total, self.size = [], 0, 0

    def feed(self, packet):
        if len(packet) > 8192:
            self.reset()
            raise ProtocolError("a pairing packet is too large")
        if len(packet) < 3 or packet[0] != 0xFE:
            return packet
        index, total = packet[1], packet[2]
        if not total:
            self.reset()
            return None
        if index == 0 or total != self.total:
            self.reset()
            self.total = total
        if index != len(self.parts) or index >= total:
            self.reset()
            return None
        self.size += len(packet) - 3
        if self.size > 8192:
            self.reset()
            raise ProtocolError("a pairing message is too large")
        self.parts.append(packet[3:])
        if len(self.parts) != total:
            return None
        held, _ = b"".join(self.parts), self.reset()
        return held


class PairingController:
    """The phone flow, kept away from CoreBluetooth so tests can drive it."""

    def __init__(self, session, sdk_token, send, verify, save, complete,
                 say=lambda text: None, online=True):
        self.session, self.sdk_token = session, sdk_token
        self._send_packets, self.verify, self.save = send, verify, save
        self.complete, self.say, self.online = complete, say, online
        self.assembler = PacketAssembler()
        self.encrypted_only = self.provisioning = self.stopped = False
        self.generation = 0

    def disconnect(self):
        self.generation += 1
        self.stopped = True
        self.session.reset()
        self.assembler.reset()

    def _send(self, value):
        self._send_packets(encode_packets(json.dumps(
            value, separators=(",", ":")).encode()))

    def _status(self, status):
        held = {"type": "status", "status": status}
        if status == "pairing_confirmed" and self.sdk_token:
            held["sdk_token"] = self.sdk_token
        self._send(self.session.encrypt(held))

    def receive(self, packet):
        if self.stopped:
            return
        raw = self.assembler.feed(packet)
        if raw is None:
            return
        command = json.loads(raw.decode("utf-8"))
        if not isinstance(command, dict):
            raise ProtocolError("the phone sent an invalid pairing message")
        session, encrypted = self.session, False
        if command.get("action") == "pairing_encrypted":
            command, encrypted = session.decrypt(command), True
        action = command.get("action")
        if action == "get_device_info":
            held = {"type": "device_info",
                    "node_id": session.identity["node_id"],
                    "version": session.version, "build_sha": "",
                    "network_ready": self.online}
            held.update(session.info())
            self._send(held)
            return
        if not encrypted and action == "pairing_client_hello":
            self.generation += 1
            self.provisioning = False
            self._send(session.hello(command))
            self.encrypted_only = True
            return
        if not encrypted:
            if not self.encrypted_only:
                self._send_packets([b"error_encryption_required"])
            return
        if action == "pairing_client_finished":
            session.confirm(command)
            self._status("pairing_confirmed")
            self.say("==> muse: the phone approved this Mac; waiting for "
                     "its device credentials")
            return
        session.assert_confirmed()
        if action == "wifi_scan":
            self._send(session.encrypt({
                "type": "wifi_scan_result",
                "networks": ([{"ssid": "Use current connection", "rssi": -40,
                               "secure": False}] if self.online else [])}))
            return
        if action != "provision_v2":
            self._status("error_unknown_action")
            return
        if self.provisioning:
            self._status("error_operation_in_progress")
            return
        if (command.get("token_type") != "device"
                or not isinstance(command.get("ssid"), str)
                or not isinstance(command.get("password"), str)
                or not command.get("access_token")
                or not command.get("refresh_token")):
            self._status("error_missing_credentials")
            return
        session.provision()
        self.provisioning = True
        generation = self.generation
        credentials = {
            "access_token": command["access_token"],
            "refresh_token": command["refresh_token"],
            "device_id": session.identity["node_id"],
            "identity": session.identity, "sdk_token": self.sdk_token,
            "sdk_token_hint": self.sdk_token[:12],
            "api_url": command.get("api_url_v2") or "",
            "noise_host": command.get("noise_host") or "",
            "preferred_vm_id": command.get("preferred_vm_id") or "",
            "saved_at": int(time.time())}
        self._status("wifi_connecting")
        if not self.online:
            self._status("wifi_failed")
            self.provisioning = False
            return
        self._status("wifi_connected")
        try:
            self.verify(credentials)
        except BaseException:
            if self.stopped or generation != self.generation:
                return
            self._status("auth_failed")
            raise ProtocolError("Muse rejected the new credentials, or "
                                "this Mac couldn't reach Muse to check them")
        if self.stopped or generation != self.generation:
            return
        session.assert_confirmed()
        try:
            self.save(credentials)
        except BaseException:
            self._status("error_storage")
            raise ProtocolError("the pairing credentials couldn't be saved")
        self._status("auth_ok")
        self.complete(credentials)
        self.disconnect()


def validate_sdk_token(token):
    token = (token or "").strip()
    if not SDK_TOKEN.fullmatch(token):
        raise BridgeError("that doesn't look like a Muse SDK token; copy "
                          "the whole token from %s" % SDK_TOKEN_URL)
    return token


def _online():
    try:
        with socket.create_connection(("api.muse.ai", 443), timeout=5):
            return True
    except OSError:
        return False


def pair(config, say=print, token=None, prompt=None):
    """Pair this Mac once. Answers the credentials, old or new."""
    directory = gadget_dir(config)
    held = load_credentials(directory)
    if held:
        return held
    if sys.platform != "darwin":
        raise BridgeError("Bluetooth pairing currently supports macOS; "
                          "`make muse-web` is the browser fallback")
    token = token or config.env.get("MUSE_SDK_TOKEN") or ""
    if not token:
        with contextlib.suppress(OSError):
            token = (directory / "sdk_token").read_text(encoding="utf-8")
    if not token.strip():
        say("==> muse: this Mac needs to pair with Muse once.")
        say("    Get an SDK token from %s" % SDK_TOKEN_URL)
        ask = prompt or (lambda: getpass.getpass(
            "    Paste the SDK token (it won't show): "))
        token = ask()
    token = validate_sdk_token(token)
    _private_dir(directory)
    with pair_lock(directory):
        if load_credentials(directory):
            return load_credentials(directory)
        try:
            identity = identity_from_mac(
                _json_file(directory / "identity.json").get("mac"))
        except FileNotFoundError:
            identity = new_identity()
            write_private(directory / "identity.json",
                          {"mac": identity["mac"]})
        except (OSError, ValueError, BridgeError):
            raise BridgeError("the saved Muse device identity in %s isn't "
                              "readable" % directory)
        write_private(directory / "sdk_token", token + "\n")
        executable = build_pairing_helper(config, say)
        crypto = Crypto(config)
        online = _online()
        if not online:
            raise BridgeError("this Mac can't reach Muse; connect it to "
                              "the internet and run `make muse` again")
        say("==> muse: pair %s in the Muse phone app:" % identity["name"])
        say("    Settings > Devices > Developer mode > Allow community "
            "devices > Add Device")
        say("    Choose %s when it appears. This should only happen once."
            % identity["name"])
        process = subprocess.Popen(
            [str(executable)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL)
        result, completed = {}, threading.Event()

        def send(value):
            with contextlib.suppress(OSError, ValueError):
                process.stdin.write(json.dumps(value).encode() + b"\n")
                process.stdin.flush()

        def verify(credentials):
            probe = dict(credentials, refresh_token="")
            if not Account(config, probe).list_vms(refresh_if_old=False):
                raise BridgeError("no Muse machine is available")

        def save(credentials):
            if (directory / "pairing.json").exists():
                raise BridgeError("a pairing already exists")
            save_credentials(directory, credentials)

        def complete(credentials):
            result["credentials"] = credentials
            completed.set()
            send({"event": "complete"})

        controller = PairingController(
            PairingSession(crypto, identity), token,
            lambda packets: send({"event": "packets", "packets": [
                base64.b64encode(p).decode() for p in packets]}),
            verify, save, complete, say, online)
        deadline = time.monotonic() + 600
        try:
            while time.monotonic() < deadline:
                line = process.stdout.readline()
                if not line:
                    break
                if len(line) > 262144:
                    raise BridgeError("the Bluetooth helper said too much")
                try:
                    event = json.loads(line)
                except ValueError:
                    raise BridgeError("the Bluetooth helper sent an "
                                      "unreadable message")
                kind = event.get("event")
                if kind == "ready":
                    send({"event": "start", "name": identity["name"]})
                elif kind == "advertising":
                    say("==> muse: advertising %s; waiting for the phone"
                        % identity["name"])
                elif kind == "subscribed":
                    say("==> muse: the phone connected")
                elif kind == "bluetooth" and event.get("state") == 4:
                    say("==> muse: Bluetooth is off. Turn it on in System "
                        "Settings, and pairing will continue")
                elif kind == "write":
                    controller.receive(base64.b64decode(event.get("data") or ""))
                elif kind == "disconnected" and not completed.is_set():
                    raise BridgeError("the phone disconnected before pairing "
                                      "finished; run `make muse-pair` to "
                                      "try again")
                elif kind == "error":
                    raise BridgeError(str(event.get("message")
                                          or "Bluetooth pairing failed"))
                elif kind == "stopped":
                    break
        finally:
            controller.disconnect()
            crypto.close()
            with contextlib.suppress(OSError):
                process.stdin.close()
            if process.poll() is None:
                process.terminate()
                with contextlib.suppress(subprocess.TimeoutExpired):
                    process.wait(timeout=5)
        if not completed.is_set():
            raise BridgeError("pairing didn't finish; run `make muse-pair` "
                              "when the Muse phone app is ready")
        say("==> muse: paired. The credentials are private to this Mac, "
            "and later runs won't need Bluetooth")
        return result["credentials"]


# --- Reading Muse's words ---------------------------------------------------


def _clean(text):
    if not isinstance(text, str):
        return ""
    # The marker says where a card stands; the card itself says the rest.
    # Left in, it reads as something Muse typed.
    if "hatch_widget" in text:
        text = re.sub(r"\n{3,}", "\n\n",
                      WIDGET_MARKER.sub("", text)).strip("\n")
    return CONTROL.sub("", text)


def _bare_id(value):
    if not isinstance(value, str) or not value or len(value.encode()) > 512:
        return ""
    prefix = "assistant-msg-"
    return value[len(prefix):] if value.startswith(prefix) else value


def _transcript_text(value, message_id=""):
    if isinstance(value, str):
        return value
    if not isinstance(value, dict) or not isinstance(value.get("messages"), list):
        return None
    wanted = _bare_id(message_id)
    for row in reversed(value["messages"]):
        if not isinstance(row, dict) or row.get("role") != "assistant":
            continue
        if wanted and _bare_id(row.get("id")) != wanted:
            continue
        if not isinstance(row.get("content"), list):
            return "" if wanted else None
        texts = [block["text"] for block in row["content"]
                 if isinstance(block, dict) and block.get("type") == "text"
                 and str(block.get("recipient") or "").strip().lower()
                 != "commentary"
                 and isinstance(block.get("text"), str) and block["text"]]
        if wanted or texts:
            return "\n".join(texts)
    return None


def _final_text(payload, message_id=""):
    if isinstance(payload.get("display_text"), str):
        return payload["display_text"]
    held = _transcript_text(payload.get("transcript"), message_id)
    if held is not None:
        return held
    content = payload.get("content")
    if isinstance(content, str) and content:
        return content
    if isinstance(content, list):
        texts = [b.get("text") for b in content if isinstance(b, dict)
                 and b.get("type") in (None, "text")
                 and isinstance(b.get("text"), str)]
        return "\n".join(texts) if texts else None
    return payload.get("text") if isinstance(payload.get("text"), str) else None


def _timestamp(*held):
    """Muse's time in seconds, whichever spelling a row arrived with."""
    import datetime
    for source in held:
        if not isinstance(source, dict):
            continue
        for key in ("created_at", "createdAt", "message_created_at",
                    "timestamp", "ts", "time", "occurred_at", "sent_at",
                    "created_at_ms", "timestamp_ms", "ts_ms"):
            value = source.get(key)
            if isinstance(value, bool) or value is None:
                continue
            if isinstance(value, (int, float)):
                seconds = value / 1000 if value > 10_000_000_000 else value
                if 100_000_000 < seconds < 10_000_000_000:
                    return int(seconds)
            if isinstance(value, str) and value:
                if value.isdigit():
                    return _timestamp({"created_at": int(value)})
                with contextlib.suppress(ValueError):
                    parsed = datetime.datetime.fromisoformat(
                        value.replace("Z", "+00:00"))
                    if parsed.tzinfo is None:
                        parsed = parsed.replace(tzinfo=datetime.timezone.utc)
                    return int(parsed.timestamp())
    return 0


# --- Cards a message carried ------------------------------------------------
#
# Muse puts cards in ``payload.widgets[]`` beside an assistant message's
# words, and marks where one stands with a ``[[hatch_widget:<id>]]`` line in
# the text. The published clients between them read exactly three kinds --
# ``option`` (data.options, state.data.selectedText), ``space_build_completed``
# and ``hotel_results`` -- plus fallback_text for everything else. The rest of
# the catalog (custom HTML, list and agenda cards, places, picture pickers,
# ideas, app controls, briefings and approvals) isn't in the gadget SDK, so
# this bridge doesn't get to decide which of it matters. It keeps every
# widget whole, caps the parts that could bloat a store file, and writes the
# *shape* of anything unrecognized to a local log, so a card Hanabi draws
# plainly today can be drawn properly once somebody can see what it holds.

WIDGET_HTML_CAP = 1 << 20
WIDGET_STATE_CAP = 256 << 10
WIDGET_MARKER = re.compile(r"\[\[hatch_widget:[^\]\n]*\]\]?\]?")
KNOWN_WIDGET_PARTS = (
    "option", "quick_reply", "choice", "html", "custom", "interactive",
    "space", "list", "hotel", "flight", "experience", "car", "train", "bus",
    "ferry", "travel", "booking", "agenda", "week_ahead", "schedule",
    "calendar", "itinerary", "trip", "map", "place", "image", "picture",
    "idea", "navigation", "nav", "ui_control", "app_control", "results",
    "links",
)


def _node(value):
    """Data and state can arrive JSON-encoded; one place copes."""
    if isinstance(value, (dict, list)):
        return value
    if isinstance(value, str):
        with contextlib.suppress(ValueError):
            held = json.loads(value)
            if isinstance(held, (dict, list)):
                return held
    return {}


def _widget_html(widget, data):
    for source in (data, widget):
        if isinstance(source, dict):
            for key in ("html", "document", "markup", "source_html"):
                if isinstance(source.get(key), str) and source[key]:
                    return source, key
    return None, ""


def sanitize_widgets(raw):
    """Every widget, kept whole, with the unbounded parts bounded.

    An HTML widget over 1 MB loses its markup and keeps a sentence saying
    so, because truncating markup would run half a program and dropping
    the card would hide that anything was there.
    """
    if not isinstance(raw, list):
        return []
    out = []
    for widget in raw[:16]:
        if not isinstance(widget, dict):
            continue
        held = json.loads(json.dumps(widget, default=str))
        data = _node(held.get("data"))
        source, key = _widget_html(held, data)
        if source is not None and len(source[key].encode()) > WIDGET_HTML_CAP:
            # data may be a copy _node decoded, so write it back either way.
            source[key] = ""
            if isinstance(data, dict):
                data["html_too_big"] = True
                held["data"] = data
            held.setdefault("fallback_text",
                            "This widget is larger than 1 MB, so Hanabi "
                            "didn't run it.")
        state = _node(held.get("state"))
        if state and len(json.dumps(state).encode()) > WIDGET_STATE_CAP:
            held.pop("state", None)
        if len(json.dumps(held).encode()) > (2 << 20):
            held = {k: held[k] for k in
                    ("widget_id", "id", "kind", "title", "fallback_text")
                    if k in held}
            held.setdefault("fallback_text",
                            "This card was too large to keep whole.")
        out.append(held)
    return out


def widget_recognized(widget):
    kind = str(widget.get("kind") or widget.get("type") or "").lower()
    data = _node(widget.get("data"))
    if _widget_html(widget, data)[0] is not None:
        return True
    return any(part in kind for part in KNOWN_WIDGET_PARTS)


def _shape_of(value, depth=0):
    """Field names and JSON types, never a value.

    Names are made safe, shortened and capped the way r1-muse does it,
    because a card keyed by something personal must not reach a log the
    reader might share.
    """
    if isinstance(value, dict):
        out = {}
        for key in list(value)[:30]:
            safe = re.sub(r"[^A-Za-z0-9._-]", "", str(key))[:40]
            if safe:
                out[safe] = _shape_of(value[key], depth + 1) if depth < 2 \
                    else _shape_of("" if isinstance(value[key], (dict, list))
                                   else value[key])
        return out
    if isinstance(value, list):
        return [_shape_of(value[0], depth + 1)] if value and depth < 3 else []
    return {"str": "string", "bool": "boolean", "int": "number",
            "float": "number", "NoneType": "null"}.get(
                type(value).__name__, type(value).__name__)


def note_widget_shapes(config, widgets):
    """Append unrecognized kinds to muse-widget-shapes.log, once each."""
    unknown = [w for w in widgets if isinstance(w, dict)
               and not widget_recognized(w)]
    if not unknown:
        return
    path = config.config_dir / "muse-widget-shapes.log"
    seen = ""
    with contextlib.suppress(OSError):
        seen = path.read_text(errors="replace")[-262144:]
    lines = []
    for widget in unknown:
        kind = re.sub(r"[^A-Za-z0-9._-]", "",
                      str(widget.get("kind") or widget.get("type") or ""))[:60] \
            or "unnamed"
        shape = {"kind": kind,
                 "fields": _shape_of({k: v for k, v in widget.items()
                                      if k not in ("data", "state")}),
                 "data": _shape_of(_node(widget.get("data"))),
                 "state": _shape_of(_node(widget.get("state")))}
        line = json.dumps(shape, sort_keys=True)
        if line not in seen and line not in lines:
            lines.append(line)
    if not lines:
        return
    with contextlib.suppress(OSError):
        config.config_dir.mkdir(parents=True, exist_ok=True)
        with open(path, "a", encoding="utf-8") as held:
            held.write("\n".join(lines) + "\n")
        os.chmod(path, 0o600)


def widget_state_dir(config):
    named = config.env.get("HANABI_WIDGET_STATE_DIR")
    return Path(named) if named else config.config_dir / "widget-state"


def widget_state_key(session, widget_id):
    """FNV-1a over chat and widget, spelled as the app spells it."""
    held = 1469598103934665603
    for byte in (session + "\x1f" + widget_id).encode():
        held ^= byte
        held = (held * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return "%016x" % held


def read_widget_state(config, widget_id, key=""):
    directory = widget_state_dir(config)
    paths = [directory / (key + ".json")] if re.fullmatch(r"[0-9a-f]{16}", key or "") \
        else sorted(directory.glob("*.json")) if directory.is_dir() else []
    for path in paths:
        with contextlib.suppress(OSError, ValueError):
            held = _json_file(path)
            if isinstance(held, dict) and held.get("widget_id") == widget_id:
                return held
    return None


def write_widget_state(config, widget_id, state, key="", version=0):
    if not isinstance(state, dict) \
            or len(json.dumps(state).encode()) > WIDGET_STATE_CAP:
        return None
    if not re.fullmatch(r"[0-9a-f]{16}", key or ""):
        found = read_widget_state(config, widget_id)
        key = widget_state_key("", widget_id) if found is None else key
        if found is not None:
            # Keep writing the file the app already reads.
            for path in widget_state_dir(config).glob("*.json"):
                with contextlib.suppress(OSError, ValueError):
                    if _json_file(path).get("widget_id") == widget_id:
                        key = path.stem
                        break
    directory = widget_state_dir(config)
    directory.mkdir(parents=True, exist_ok=True)
    os.chmod(directory, 0o700)
    document = {"widget_id": widget_id, "version": version, "state": state}
    held = directory / ("." + key + ".held")
    held.write_text(json.dumps(document))
    os.chmod(held, 0o600)
    held.replace(directory / (key + ".json"))
    return document


def history_row(row):
    """One stored message, or None for an event that isn't words."""
    if not isinstance(row, dict):
        return None
    payload = row.get("payload") if isinstance(row.get("payload"), dict) else {}
    held = dict(payload)
    held.update({k: v for k, v in row.items() if k != "payload"})
    event = held.get("event_name") or held.get("event") or ""
    role = held.get("role")
    if event == "message.user":
        role = "user"
    elif event in ("message.assistant", "delta.message_done"):
        role = "assistant"
    elif event:
        return None
    if role not in ("user", "assistant"):
        return None
    message_id = held.get("message_id") or held.get("id") or ""
    if not isinstance(message_id, str):
        message_id = ""
    if held.get("display_text_ready") is False:
        # A draft of a reply still under way isn't history yet. The ready
        # row for the same id is, and dedupe below keeps the later one.
        return None
    text = _final_text(held, message_id)
    if text is None:
        text = ""
    text = _clean(text)
    if role == "user":
        # The transcript spelling for an attachment isn't something the
        # reader typed, and a voice note placeholder isn't words either.
        text = text.split("\n[file:")[0]
        if text.strip() == "[Voice note]":
            text = ""
    widgets = sanitize_widgets(held.get("widgets") or payload.get("widgets"))
    if not text.strip() and not widgets:
        return None
    meta = held.get("meta") if isinstance(held.get("meta"), dict) else {}
    return {"role": role, "text": text, "message_id": message_id,
            "seq": held.get("seq") if isinstance(held.get("seq"), int) else 0,
            "created_at": _timestamp(held, payload, meta),
            "session_id": held.get("session_id") or payload.get("session_id") or "",
            "widgets": widgets}


def spaces_in(rows):
    found = {}
    for row in rows:
        widgets = row.get("widgets") if isinstance(row, dict) else None
        if not isinstance(widgets, list):
            continue
        for widget in widgets:
            if not isinstance(widget, dict) \
                    or widget.get("kind") != "space_build_completed":
                continue
            data = widget.get("data")
            if isinstance(data, str):
                with contextlib.suppress(ValueError):
                    data = json.loads(data)
            if not isinstance(data, dict) \
                    or data.get("construction_status") == "failed":
                continue
            slug = data.get("space_slug") or data.get("slug") or ""
            if not isinstance(slug, str) or not SPACE_SLUG.fullmatch(slug):
                continue
            name = data.get("display_name") or data.get("name") or slug
            found[slug] = _clean(str(name))[:160] or slug
    return found


def _same_words(text):
    # A web import holds rendered words; Muse holds markdown. Bold markers,
    # links and spacing aren't a different conversation.
    return re.sub(r"[^0-9a-z]+", " ", (text or "").lower()).strip()


def merge_rows(held, rows, now=None, authoritative=False, title="Main chat"):
    """Fold Muse's rows into Hanabi's file, in Muse's order.

    Message ids do the joining when both sides have them, and the words
    themselves when a web import hasn't got an id. The order matters more
    than it looks: a web import stamped every message with the import time,
    so sorting local-only rows by those times parked old chats after the
    newest fetched window and made a fresh import read as out of date.
    Fetched rows therefore keep their own sequence, while a local row Muse
    doesn't name stays beside the neighbours it already had. An unsent tail
    stays at the end, where Hanabi left it.
    """
    now = int(time.time()) if now is None else now
    if not isinstance(held, dict):
        held = {"version": 1, "provider": "muse", "title": title,
                "title_is_human": False, "model": MODEL,
                "created_at": now, "updated_at": now, "archived": False,
                "messages": []}
    local = [dict(m) for m in held.get("messages") or []
             if isinstance(m, dict) and m.get("role") in ("user", "assistant")
             and isinstance(m.get("text"), str)]
    before = json.dumps(local, sort_keys=True)
    # Rows arrive in conversation order from the pager, but seq is the proof.
    rows = sorted(rows, key=lambda r: r.get("seq") or 0) \
        if rows and all(r.get("seq") for r in rows) else list(rows)
    by_id = {}
    for message in local:
        held_id = message.get("local_id") or ""
        if isinstance(held_id, str) and held_id.startswith("muse-gadget:"):
            by_id[_bare_id(held_id[12:])] = message
    used, fetched = set(), []
    for row in rows:
        bare = _bare_id(row.get("message_id"))
        message = by_id.get(bare) if bare else None
        if message is not None and id(message) in used:
            message = None
        if message is None:
            words = _same_words(row["text"])
            message = next((m for m in local
                            if id(m) not in used and not str(
                                m.get("local_id") or "").startswith("muse-gadget:")
                            and m["role"] == row["role"]
                            and words and _same_words(m["text"]) == words), None)
        if message is None:
            message = {"id": 0, "role": row["role"], "text": row["text"],
                       "created_at": row.get("created_at") or now,
                       "local_id": "", "complete": True}
        used.add(id(message))
        fetched.append(message)
        if bare:
            message["local_id"] = "muse-gadget:" + row["message_id"]
            by_id[bare] = message
        message["text"] = row["text"]
        # A page that carries cards replaces them; one that doesn't mention
        # cards isn't saying they went away.
        if row.get("widgets"):
            message["widgets"] = row["widgets"]
        message["complete"] = True
        if row.get("created_at"):
            message["created_at"] = row["created_at"]

    rest = [m for m in local if id(m) not in used]
    if not fetched:
        messages = local
    elif not rest:
        messages = fetched
    elif not authoritative:
        # An incremental page or a live row: new words go after what's here,
        # except rows that matched in place.
        messages = list(local)
        for message in fetched:
            if message not in messages:
                messages.append(message)
    else:
        place = {id(m): i for i, m in enumerate(local)}
        matched = [(place[id(m)], i) for i, m in enumerate(fetched)
                   if id(m) in place]
        if not matched:
            messages = rest + fetched
        else:
            messages, at = [], 0
            # Local rows before a matched neighbour keep that side of it.
            # The tail after the last neighbour is the one exception below.
            for i, message in enumerate(fetched):
                here = place.get(id(message))
                if here is not None:
                    while at < len(rest) and place[id(rest[at])] < here:
                        messages.append(rest[at]); at += 1
                messages.append(message)
            tail = rest[at:]
            # A prompt Hanabi hasn't sent yet (with its empty reply row) is
            # genuinely newest. Complete words past the fetched tip aren't:
            # Muse's window reaches the tip, so they're an old copy the
            # matcher couldn't join, and leaving them last is exactly what
            # made the chat look stale. Keep them, but before the tip.
            unsent = []
            while tail and (not tail[-1].get("complete", True)
                            or not tail[-1]["text"].strip()):
                unsent.insert(0, tail.pop())
            if tail and tail[-1]["role"] == "user" and unsent:
                unsent.insert(0, tail.pop())
            elif tail and len(tail) == 1 and tail[0]["role"] == "user" \
                    and not str(tail[0].get("local_id") or "").startswith("muse-gadget:"):
                # One lone prompt with no reply reads as unsent, not stale.
                unsent = tail; tail = []
            if tail:
                messages = messages[:-1] + tail + messages[-1:]
            messages += unsent
    # Ids are Hanabi's sort key, so the order above has to become them.
    # Only renumber when the order or membership actually moved.
    if [id(m) for m in messages] != [id(m) for m in local] or any(
            not isinstance(m.get("id"), int) or m["id"] <= 0 for m in messages) \
            or len({m.get("id") for m in messages}) != len(messages):
        for index, message in enumerate(messages, 1):
            message["id"] = index
    if not held.get("title"):
        held["title"] = title
    held["messages"] = messages
    held["next_seq"] = max([m["id"] for m in messages] + [0]) + 1
    fetched_times = [r["created_at"] for r in rows if r.get("created_at")]
    times = [m.get("created_at") or 0 for m in messages if m.get("created_at")]
    if times:
        held["created_at"] = min(times + [held.get("created_at") or min(times)])
        # The newest fetched message sets the chat's time on a full refresh.
        # A web import's stamp would otherwise keep every old chat pinned to
        # import day, whatever happened in it since.
        held["updated_at"] = max(fetched_times) if authoritative and fetched_times \
            else max(times)
    last = next((m["text"] for m in reversed(messages) if m["text"]), "")
    held["preview"] = re.sub(r"\s+", " ", last).strip()[:160]
    return held, before != json.dumps(messages, sort_keys=True)


def merge_main(held, rows, now=None):
    return merge_rows(held, rows, now=now, authoritative=True)


class Turn:
    """One request, picked out of a chat other clients may also be using.

    The subscription isn't per-turn. Events wait until Muse acknowledges
    the message, then the message's own ``message.user`` row opens the
    answer and somebody else's closes it again. A reply naming the request
    or an accepted reply as its parent always counts, because live deltas
    often carry no parent at all.
    """

    def __init__(self, session_id=None):
        self.session_id = session_id
        self.user_ids = None
        self.after_note = False
        self.held = []
        self.sequences = {"row": 0, "live": 0}
        self.replies = {}
        self.order = []
        self.active = False
        self.finished = False
        self.running = set()
        self.last = time.monotonic()

    def take(self, event):
        if event.get("event") not in (
                "message.user", "message.assistant", "delta.message_start",
                "delta.text_append", "delta.message_done", "agent.status",
                "task.status"):
            return
        seq = event.get("seq")
        if isinstance(seq, int) and not isinstance(seq, bool) and seq > 0:
            kind = "row" if event.get("event") in (
                "message.user", "message.assistant") else "live"
            if seq <= self.sequences[kind]:
                return
            self.sequences[kind] = seq
        if self.user_ids is None:
            if len(self.held) >= 256:
                raise ProtocolError("too many chat events arrived before "
                                    "Muse acknowledged the message")
            self.held.append(event)
            return
        self._route(event)

    def acknowledge(self, result, fresh=False):
        ids = {held for held in (result.get("message_id"),
                                 result.get("reply_to_message_id"))
               if isinstance(held, str) and held}
        if not ids:
            raise ProtocolError("Muse accepted the message without naming it")
        session = result.get("session_id")
        if isinstance(session, str) and session:
            if self.session_id and session != self.session_id:
                raise ProtocolError("Muse acknowledged a different chat")
            self.session_id = self.session_id or session
        self.user_ids, self.after_note = ids, fresh
        held, self.held = self.held, []
        for event in held:
            self._route(event)

    def _route(self, event):
        payload = event.get("payload")
        if event.get("type") != "event" or not isinstance(payload, dict):
            return
        chat = payload.get("session_id") or event.get("session_id")
        if chat and self.session_id and chat != self.session_id:
            return
        message_id = (payload.get("message_id") or event.get("message_id")
                      or payload.get("id") or "")
        if event.get("event") == "message.user":
            self.after_note = message_id in self.user_ids
            return
        parent = payload.get("reply_to_message_id") or payload.get("parent_message_id")
        if (self.after_note or parent in self.user_ids
                or _bare_id(message_id) in self.replies
                or _bare_id(parent) in self.replies):
            self._feed(event, payload, message_id, parent)

    def _feed(self, event, payload, message_id, parent):
        name = event.get("event")
        if name in ("agent.status", "task.status"):
            parent_reply = _bare_id(parent) in self.replies
            if parent and parent not in self.user_ids and not parent_reply \
                    and not self.after_note:
                return
            status = payload.get("status")
            activity = payload.get("activity_code")
            terminal = status in ("completed", "failed", "errored",
                                  "cancelled", "canceled")
            task = payload.get("task_id")
            if name == "task.status":
                if status == "running" and isinstance(task, str):
                    self.running.add(task)
                if terminal and isinstance(task, str):
                    self.running.discard(task)
                if status:
                    self.finished = bool(terminal and not self.running)
            if isinstance(activity, str):
                self.active = activity not in (
                    "", "online", "idle", "completed", "failed", "errored",
                    "cancelled", "canceled")
            elif status:
                self.active = status != "idle" and not terminal
            if self.running:
                self.active, self.finished = True, False
            elif self.finished:
                self.active = False
            self.last = time.monotonic()
            return
        if name not in ("delta.message_start", "delta.text_append",
                        "delta.message_done", "message.assistant"):
            return
        bare = _bare_id(message_id)
        if not bare or payload.get("role") == "user" \
                or message_id in self.user_ids:
            return
        reply = self.replies.get(bare)
        if parent and _bare_id(parent) == bare:
            parent = None
            if reply is None and not self.after_note:
                return
        if parent and parent not in self.user_ids \
                and _bare_id(parent) not in self.replies:
            # An explicit foreign parent wins over arriving at a busy time.
            return
        if reply is None:
            if len(self.replies) >= 32:
                raise ProtocolError("Muse sent too many messages for one turn")
            reply = {"id": message_id, "text": "", "streamed": "",
                     "done": False}
            self.replies[bare] = reply
            self.order.append(bare)
        if name == "delta.text_append" and isinstance(payload.get("text"), str) \
                and not reply["done"]:
            piece = _clean(payload["text"])
            reply["text"] += piece
            reply["streamed"] += piece
        if name == "message.assistant" or (
                name == "delta.message_done" and not reply["done"]):
            ready = name == "delta.message_done" or \
                payload.get("display_text_ready") is not False
            final = _final_text(payload, reply["id"])
            if final is not None and (ready or (final and not reply["done"])):
                reply["text"] = _clean(final)
            if ready:
                reply["done"] = True
        if len(reply["text"].encode()) > 512 * 1024:
            raise ProtocolError("Muse's reply is larger than this bridge "
                                "will hold")
        self.last = time.monotonic()

    def text(self):
        pieces = []
        for bare in self.order:
            reply = self.replies[bare]
            # Deltas went out as they arrived and a stream can't take them
            # back. A final that extends them contributes its suffix; one
            # that rewrote them doesn't get appended as a second answer.
            held = reply["streamed"]
            if reply["text"].startswith(held):
                held = reply["text"]
            elif not held:
                held = reply["text"]
            if held.strip():
                pieces.append(held)
        return "\n\n".join(pieces)

    def complete(self, now=None):
        now = time.monotonic() if now is None else now
        if self.user_ids is None or self.active:
            return False
        replies = list(self.replies.values())
        if any(not reply["done"] for reply in replies):
            return False
        if self.text().strip():
            return self.finished or now - self.last >= 3
        return self.finished and now - self.last >= (1 if replies else 3)


def decode_events(chunks):
    """NDJSON from arbitrary chunks, without losing a split character."""
    buffer = b""
    for chunk in chunks:
        buffer += chunk
        if len(buffer) > MAX_EVENT_BYTES and b"\n" not in buffer:
            raise ProtocolError("Muse sent an oversized chat event")
        while b"\n" in buffer:
            line, buffer = buffer.split(b"\n", 1)
            if len(line) > MAX_EVENT_BYTES:
                raise ProtocolError("Muse sent an oversized chat event")
            if line.strip():
                with contextlib.suppress(ValueError, UnicodeDecodeError):
                    held = json.loads(line.decode("utf-8"))
                    if isinstance(held, dict) and held.get("type") == "event":
                        yield held
    if buffer.strip():
        with contextlib.suppress(ValueError, UnicodeDecodeError):
            held = json.loads(buffer.decode("utf-8"))
            if isinstance(held, dict) and held.get("type") == "event":
                yield held


# --- The bridge's own state and Muse client --------------------------------


def load_gadget_state(config):
    try:
        held = _json_file(gadget_state_path(config))
    except (OSError, ValueError):
        held = {}
    if not isinstance(held.get("sessions"), dict):
        held["sessions"] = {}
    if not isinstance(held.get("spaces"), dict):
        held["spaces"] = {}
    held.setdefault("version", 1)
    held.setdefault("history_seq", 0)
    return held


def save_gadget_state(config, state):
    write_private(gadget_state_path(config), state)


class Client:
    def __init__(self, config, account=None, crypto=None):
        self.config = config
        self.crypto = crypto or Crypto(config)
        self.account = account
        self.connection = None
        self.vm = None
        self.lock = threading.Lock()
        self.state_lock = threading.RLock()
        self.turn_locks = {}
        self._importing = threading.Lock()  # held by the one import running
        self.state = load_gadget_state(config)
        self.main_ids = set()
        self.pending_live = {}
        self.live_chats = set()
        self.last_sync = 0
        self.closed = False

    def close(self):
        self.closed = True
        if self.connection:
            self.connection.close()
        self.crypto.close()

    def connect(self, force=False):
        with self.lock:
            if self.connection and not self.connection.dead and not force:
                return self.connection
            if self.connection:
                self.connection.close()
            if self.account is None:
                self.account = Account(self.config)
            error = None
            for attempt in range(4):
                vm = self.account.choose_vm()
                named = self.config.env.get("HANABI_MUSE_GADGET_NOISE_URL")
                url = named or ("wss://%s/v1/noise?vm_id=%s" % (
                    self.account.noise_host,
                    urllib.parse.quote(vm["id"], safe="-_.!~*'()")))
                try:
                    connection = NoiseConnection.connect(
                        self.crypto, url, vm["auth_token"])
                    break
                except HttpStatus as caught:
                    error = caught
                    if caught.status in (401, 403) and attempt == 0:
                        continue  # the edge token can expire on its own
                    if caught.status in (502, 503, 504) and attempt < 3:
                        # A suspended machine has no route until the account
                        # service wakes it, and resuming takes a little while.
                        self.account.wake(vm["id"])
                        time.sleep(5 * (attempt + 1))
                        continue
                    raise BridgeError(
                        "Muse's machine refused the Gadget connection "
                        "(HTTP %d)" % caught.status)
                except OSError as caught:
                    error = caught
                    if attempt >= 3:
                        raise BridgeError("this Mac couldn't reach Muse's "
                                          "machine")
                    time.sleep(2 * (attempt + 1))
            else:
                raise BridgeError("this Mac couldn't reach Muse's machine") \
                    from error
            self.connection, self.vm = connection, vm
            with contextlib.suppress(BridgeError):
                connection.register(self.account.credentials["device_id"])
                connection.registered.wait(3)
            return connection

    def request(self, method, path, body=b"", headers=None, timeout=60,
                limit=MAX_RESPONSE_BYTES, retry=True):
        try:
            return self.connect().request(
                method, path, body, headers, timeout=timeout, limit=limit)
        except BridgeError:
            if not retry or method != "GET":
                raise
            # A line that died while nobody was looking is ordinary. One
            # fresh connection for a read is safe; a message whose delivery
            # is ambiguous never goes twice.
            return self.connect(force=True).request(
                method, path, body, headers, timeout=timeout, limit=limit)

    def history(self, limit=200, after=None, session=None, before=None):
        query = {"limit": limit}
        if after:
            query["after_seq"] = after
        if before:
            query["before_seq"] = before
        if session:
            query["session_id"] = session
        path = "/chat/history?" + urllib.parse.urlencode(query)
        status, _, raw = self.request("GET", path, timeout=60)
        if not 200 <= status < 300:
            raise HttpStatus(status, "/chat/history")
        try:
            held = json.loads(raw)
        except ValueError:
            raise ProtocolError("Muse sent unreadable chat history")
        result = held.get("result") if isinstance(held, dict) else None
        if not isinstance(result, dict) \
                or not isinstance(result.get("chat_events"), list):
            raise ProtocolError("Muse's history hasn't got chat_events")
        return result["chat_events"], bool(result.get("has_more"))

    def _history_page(self, limit, **held):
        while True:
            try:
                return self.history(limit, **held)
            except (ProtocolError, HttpStatus) as error:
                # A refused parameter isn't an oversized window. Only a
                # response this bridge couldn't hold earns a smaller page.
                if limit <= 25 or held.get("before") or held.get("session"):
                    raise
                limit = max(25, limit // 4)

    def fetch_history(self, session=None, after=None):
        """Every row up to the tip, whichever end the first page came from.

        ``limit=1`` is the latest message in the SDK's own client, so a
        plain page is the newest window and ``after_seq`` walks forward
        from a cursor. This doesn't trust that reading alone: it probes the
        tip first, pages forward until the cursor reaches it, and tries
        ``before_seq`` for older rows while accepting only rows that really
        are older. A server that ignores or refuses that parameter still
        leaves us holding the newest window, never an old one.
        """
        limit = int(self.config.env.get("HANABI_MUSE_HISTORY_LIMIT") or 200)
        tip_raw, _ = self.history(1, session=session)
        tip = max([r.get("seq") or 0 for r in tip_raw
                   if isinstance(r, dict)] + [0])
        rows, seen = [], {}

        def take(raw):
            for row in (history_row(r) for r in raw):
                if not row:
                    continue
                if row.get("session_id") and session \
                        and row["session_id"] != session:
                    continue
                key = _bare_id(row["message_id"]) or (
                    "%s:%s:%s" % (row["seq"], row["role"], row["text"]))
                if key in seen:
                    rows[seen[key]] = row
                else:
                    seen[key] = len(rows); rows.append(row)
            return [r.get("seq") or 0 for r in raw if isinstance(r, dict)]

        raw, more = self._history_page(limit, after=after, session=session)
        seqs = take(raw)
        cursor = max(seqs + [after or 0])
        while cursor and (cursor < tip or (more and len(raw) >= limit)):
            raw, more = self._history_page(limit, after=cursor, session=session)
            seqs = take(raw)
            higher = max(seqs + [0])
            if higher <= cursor:
                break
            cursor = higher
            if len(rows) > 50000:
                break
        if after is None and rows:
            oldest = min([r["seq"] for r in rows if r["seq"]], default=0)
            for _ in range(100):
                if not oldest or len(rows) > 50000:
                    break
                try:
                    raw, _more = self.history(limit, session=session,
                                              before=oldest)
                except (ProtocolError, HttpStatus):
                    break
                older = [r for r in raw if isinstance(r, dict)
                         and 0 < (r.get("seq") or 0) < oldest]
                if not older:
                    break
                seqs = take(older)
                nxt = min([s for s in seqs if s] + [oldest])
                if nxt >= oldest:
                    break
                oldest = nxt
        rows.sort(key=lambda r: r.get("seq") or 0)
        return rows, tip

    def known_chats(self):
        """(chat, session) for the main chat and every side chat on disk."""
        out = [("muse-main", None)]
        directory = self.config.store_dir() / "muse"
        names = set(self.state.get("sessions", {}))
        if directory.is_dir():
            names |= {p.stem for p in directory.glob("*.json")}
        for chat in sorted(names):
            if chat == "muse-main" or not re.fullmatch(
                    r"[A-Za-z0-9._-]{1,128}", chat):
                continue
            session = self.state.get("sessions", {}).get(chat)
            if not session:
                candidate = chat[5:] if chat.startswith("muse-") else ""
                # Only a real UUID names a chat Muse might know. A counted
                # local chat with no session yet has nothing to refresh.
                session = candidate if UUID_TEXT.fullmatch(candidate) else None
            if session:
                out.append((chat, session))
        return out

    def _write_rows(self, chat, session, rows, authoritative=False):
        for row in rows:
            note_widget_shapes(self.config, row.get("widgets") or [])
        spaces = spaces_in(rows)
        # Callers hold this chat's turn lock for the write, never for the
        # fetch that came before it.
        with self.state_lock:
            changed = False
            if rows:
                path = self.config.store_dir() / "muse" / (chat + ".json")
                held = None
                with contextlib.suppress(OSError, ValueError):
                    held = _json_file(path)
                if held is not None or chat == "muse-main":
                    document, changed = merge_rows(
                        held, rows, authoritative=authoritative)
                    # An import that found nothing new writes nothing.
                    # Hanabi watches this directory's stamps, so a rewrite
                    # of the same words would read as news every launch.
                    if changed or held is None:
                        muse_bridge.write_chat(self.config, chat, document)
            self.state["spaces"].update(spaces)
            cursor = max([r.get("seq") or 0 for r in rows] + [0])
            if cursor:
                seqs = self.state.setdefault("history_seqs", {})
                seqs[session or ""] = max(cursor, seqs.get(session or "", 0))
                if not session:
                    self.state["history_seq"] = seqs[""]
            save_gadget_state(self.config, self.state)
        return changed

    def sync_chat(self, chat, session=None, full=True, locked=False):
        # The fetch runs beside anything, including a turn in this chat;
        # only the merge below waits for that turn. Holding the turn lock
        # across every history page meant a send during a background import
        # queued behind the whole import.
        seqs = self.state.get("history_seqs", {})
        after = None if full else (seqs.get(session or "")
                                   or (self.state.get("history_seq")
                                       if not session else None) or None)
        rows, _tip = self.fetch_history(session, after=after)
        if session and rows:
            # If the machine ignored session_id, these are main-chat rows.
            # Writing them into a side chat would be far worse than stale.
            ids = {_bare_id(r["message_id"]) for r in rows if r["message_id"]}
            if ids and ids <= self.main_ids:
                raise ProtocolError("Muse answered a side chat with the "
                                    "main chat, so it wasn't touched")
        if not session:
            self.main_ids |= {_bare_id(r["message_id"])
                              for r in rows if r["message_id"]}
        if locked:
            return len(rows), self._write_rows(chat, session, rows,
                                               authoritative=full)
        with self._turn_lock(session or ""):
            return len(rows), self._write_rows(chat, session, rows,
                                               authoritative=full)

    def sync(self, say=lambda text: None, full=True):
        count, changed = self.sync_chat("muse-main", None, full=full)
        refreshed = 0
        if full:
            side = self.known_chats()[1:]
            if side:
                from concurrent.futures import ThreadPoolExecutor
                def one(held):
                    try:
                        return self.sync_chat(held[0], held[1], full=True)[0] >= 0
                    except Exception:
                        return False  # one unknown chat can't stop the rest
                with ThreadPoolExecutor(max_workers=4) as pool:
                    refreshed = sum(pool.map(one, side))
            say("==> muse: imported %d main-chat message%s, refreshed %d "
                "side chat%s and %d Space%s directly from Muse" % (
                    count, "" if count == 1 else "s", refreshed,
                    "" if refreshed == 1 else "s",
                    len(self.state["spaces"]),
                    "" if len(self.state["spaces"]) == 1 else "s"))
        self.last_sync = time.monotonic()
        return count, changed

    # Live rows. A subscription per known chat means a message typed on the
    # phone lands in Hanabi's store when it happens, not at the next launch.

    def _widget_state_event(self, chat, session, event):
        """A card answered on another surface, folded into the store."""
        payload = event.get("payload") if isinstance(event.get("payload"), dict) else {}
        widget_id = payload.get("widget_id") or payload.get("id")
        state = _node(payload.get("state"))
        if not isinstance(widget_id, str) or not state:
            return
        with self._turn_lock(session or ""):
            path = self.config.store_dir() / "muse" / (chat + ".json")
            with contextlib.suppress(OSError, ValueError):
                document = _json_file(path)
                changed = False
                for message in document.get("messages") or []:
                    for widget in message.get("widgets") or []:
                        if (widget.get("widget_id") or widget.get("id")) == widget_id:
                            changed = widget.get("state") != state
                            widget["state"] = state
                if changed:
                    muse_bridge.write_chat(self.config, chat, document)

    def push_widget_state(self, widget_id, state, version=0):
        """Offer a state save to Muse's machine; say whether it took it.

        The SDK documents ``POST /widgets/state`` and, in the same breath,
        that real gadget requests to it returned HTTP 403. So this tries
        once, never retries a refusal, and reports the answer plainly: the
        local file is what the reader's checklist actually depends on.
        """
        try:
            status, _, _ = self.request(
                "POST", "/widgets/state",
                {"widget_id": widget_id, "base_version": version or 0,
                 "mutation_id": str(uuid.uuid4()), "state": state},
                {"Content-Type": "application/json"}, timeout=15,
                limit=256 * 1024)
            return 200 <= status < 300, status
        except Exception:
            return False, 0

    def _live_row(self, chat, session, event):
        if event.get("event") == "widget.state_updated":
            self._widget_state_event(chat, session, event)
            return
        row = history_row(event)
        if not row:
            return
        if row.get("session_id") and session and row["session_id"] != session:
            return
        if not row.get("created_at"):
            row["created_at"] = int(time.time())
        with self.state_lock:
            self.pending_live.setdefault(chat, []).append((session, row))
        self._flush_live(chat)

    def _flush_live(self, chat):
        session = dict(self.known_chats()).get(chat) \
            if chat != "muse-main" else None
        lock = self._turn_lock(session or "")
        if not lock.acquire(blocking=False):
            return  # Hanabi owns this file during its own turn
        try:
            with self.state_lock:
                held = self.pending_live.pop(chat, [])
            for session, row in held:
                self._write_rows(chat, session, [row])
        finally:
            lock.release()

    def _subscribe_loop(self, chat, session):
        backoff = 1
        while not self.closed:
            stream_id = None
            try:
                connection = self.connect()
                stream_id, stream = connection.open(
                    "POST", "/chat/subscribe",
                    {"session_id": session} if session else {},
                    {"Content-Type": "application/json",
                     "accept": "application/x-ndjson"}, timeout=20)
                if stream.status == 404:
                    return  # Muse doesn't know this chat yet
                if not 200 <= stream.status < 300:
                    raise HttpStatus(stream.status, "/chat/subscribe")
                backoff = 1
                # Whatever arrived while this line was down, in one page.
                with contextlib.suppress(Exception):
                    self.sync_chat(chat, session, full=False)
                def chunks():
                    while not self.closed:
                        chunk = stream.chunks.get()
                        if chunk is None:
                            return
                        yield chunk
                for event in decode_events(chunks()):
                    self._live_row(chat, session, event)
            except Exception:
                pass
            finally:
                if stream_id is not None and self.connection:
                    with contextlib.suppress(Exception):
                        self.connection.cancel(stream_id)
            if self.closed:
                return
            time.sleep(backoff)
            backoff = min(backoff * 2, 60)

    def start_live(self):
        for chat, session in self.known_chats():
            if chat in self.live_chats:
                continue
            self.live_chats.add(chat)
            threading.Thread(target=self._subscribe_loop,
                             args=(chat, session), daemon=True).start()

    def refresh_if_stale(self, seconds=15):
        if time.monotonic() - self.last_sync < seconds:
            return
        self.last_sync = time.monotonic()
        self.import_in_background(full=True)

    @property
    def importing(self):
        return self._importing.locked()

    def import_in_background(self, say=lambda text: None, full=True):
        """Connect and import off the launch path. True when one started.

        The bridge used to do this before it opened its loopback server, so
        `make muse` couldn't show a window until Muse's machine had woken,
        answered every history page and merged them -- a wait with a
        three-minute deadline on it, in front of chats that were already on
        this Mac. Hanabi watches the store directory now, so an import that
        lands seconds after the window does is one the sidebar picks up on
        its own, and a send during the import connects on its own behalf.
        """
        if not self._importing.acquire(blocking=False):
            return False

        def run():
            try:
                self.connect()
                self.sync(say, full=full)
                self.start_live()
            except Exception as error:  # the window is already up
                say("==> muse: couldn't import history this time (%s); "
                    "sending still works, and the bridge will try again"
                    % error)
            finally:
                self._importing.release()
        threading.Thread(target=run, daemon=True).start()
        return True

    def session_for(self, chat):
        if not chat or chat == "muse-main":
            return None
        with self.state_lock:
            held = self.state["sessions"].get(chat)
            if isinstance(held, str) and held:
                return held
            # A web import named its thread with a UUID. Try that id first:
            # subscribing tells us whether Muse knows it as a side chat,
            # and a 404 makes the turn carry its history into a fresh one
            # rather than silently starting empty.
            candidate = chat[5:] if chat.startswith("muse-") else ""
            session = candidate if UUID_TEXT.fullmatch(candidate) \
                else str(uuid.uuid4())
            self.state["sessions"][chat] = session
            save_gadget_state(self.config, self.state)
            return session

    def space_file(self, slug, path):
        if slug not in self.state.get("spaces", {}):
            raise HttpStatus(404, "/spaces")
        parts = path.split("/")
        if (not path or any(part in ("", ".", "..") for part in parts)
                or "\\" in path or "\x00" in path):
            raise HttpStatus(404, "/spaces")
        remote = "workspace/ts-spaces/%s/.space-build/%s" % (slug, path)
        encoded = "/".join(urllib.parse.quote(part, safe="")
                           for part in remote.split("/"))
        data = b""
        while len(data) <= MAX_RESPONSE_BYTES:
            first = len(data)
            status, headers, piece = self.request(
                "GET", "/fs/raw/" + encoded,
                headers={"Range": "bytes=%d-%d" % (first, first + 262143)},
                timeout=60, limit=MAX_RESPONSE_BYTES)
            if status == 200:
                return piece
            if status != 206:
                raise HttpStatus(status, "/fs/raw")
            if not piece:
                break
            data += piece
            total = None
            found = re.search(r"/(\d+)\Z", headers.get("content-range", ""))
            if found:
                total = int(found.group(1))
            if (total is not None and len(data) >= total) or len(piece) < 262144:
                break
        if len(data) > MAX_RESPONSE_BYTES:
            raise ProtocolError("that Space file is too large")
        return data

    def _turn_lock(self, key):
        with self.state_lock:
            return self.turn_locks.setdefault(key, threading.Lock())

    def chat(self, body, on_text, tick=lambda: None):
        # plan_turn already knows Hanabi's request shape. Giving it a known
        # address asks for only the newest words; giving it none carries a
        # fork's history in plain words, once.
        chat, _, _ = muse_bridge.plan_turn(body, {"threads": {}})
        session = self.session_for(chat)
        with self._turn_lock(session or ""):
            # Opening a chat to send in it is exactly when stale words show.
            # Hanabi has already saved the prompt, and the merge keeps an
            # unsent tail, so refreshing here can't eat it.
            with contextlib.suppress(Exception):
                self.sync_chat(chat or "muse-main", session, full=True,
                               locked=True)
            held = self._chat(body, chat, session, on_text, tick)
        self._flush_live(chat or "muse-main")
        self.start_live()
        return held

    def _chat(self, body, chat, session, on_text, tick):
        connection = self.connect()
        turn = Turn(session)
        subscription = [None]
        failure = []

        def subscribe():
            stream_id, stream = connection.open(
                "POST", "/chat/subscribe",
                {"session_id": session} if session else {},
                {"Content-Type": "application/json",
                 "accept": "application/x-ndjson"}, timeout=20)
            if not 200 <= stream.status < 300:
                status = stream.status
                connection.cancel(stream_id)
                raise HttpStatus(status, "/chat/subscribe")
            subscription[0] = stream_id

            def read():
                def chunks():
                    while True:
                        chunk = stream.chunks.get()
                        if chunk is None:
                            return
                        yield chunk
                try:
                    for event in decode_events(chunks()):
                        turn.take(event)
                    failure.append(stream.error or BridgeError(
                        "Muse closed the reply stream"))
                except BaseException as error:
                    failure.append(error)
            threading.Thread(target=read, daemon=True).start()
            return stream_id

        fresh = False
        try:
            subscribe()
        except HttpStatus as error:
            if not session or error.status != 404:
                raise BridgeError("Muse refused the chat subscription "
                                  "(HTTP %d)" % error.status)
            fresh = True
        # The main chat always exists. A side chat Muse knows needs only
        # the new words; a fresh one needs whatever history Hanabi holds.
        state = {"threads": {chat: "gadget"} if chat and not fresh else {}}
        _, _, prompt = muse_bridge.plan_turn(body, state)
        request = {"message": prompt, "output_modality": "text"}
        if session:
            request["session_id"] = session
        if connection.registered.is_set() and self.account:
            request["device_id"] = self.account.credentials["device_id"]
        try:
            status, _, raw = connection.request(
                "POST", "/chat/stream", request,
                {"Content-Type": "application/json",
                 "accept": "application/x-ndjson"}, timeout=60,
                limit=1024 * 1024)
            if not 200 <= status < 300:
                raise BridgeError("Muse refused the message (HTTP %d)" % status)
            held = json.loads(raw)
            result = held.get("result") if isinstance(held, dict) else None
            turn.acknowledge(result if isinstance(result, dict) else held,
                             fresh=fresh)
            if fresh:
                # The message created the chat. Muse may need a beat before
                # the subscription knows it.
                for attempt in range(20):
                    try:
                        subscribe()
                        break
                    except HttpStatus as error:
                        if error.status != 404 or attempt == 19:
                            raise BridgeError(
                                "Muse created the chat but wouldn't let "
                                "Hanabi follow its reply")
                        time.sleep(0.25)
            deadline = time.monotonic() + self.config.reply_timeout
            sent = ""
            while True:
                text = turn.text()
                if text != sent:
                    if not text.startswith(sent):
                        # Only an extension can go into an append-only stream.
                        text = sent
                    else:
                        on_text(text)
                        sent = text
                if turn.complete():
                    break
                if failure and subscription[0] is not None:
                    if sent.strip():
                        break
                    raise BridgeError("Muse's reply stream ended before "
                                      "the reply did")
                if time.monotonic() >= deadline:
                    if sent.strip():
                        break
                    raise BridgeError("Muse didn't answer in time; the "
                                      "message was sent, so check the main "
                                      "chat before sending it again")
                tick()
                time.sleep(0.05)
            # Spaces built by this reply should be openable without a
            # restart. A failed refresh doesn't spoil a good answer.
            with contextlib.suppress(Exception):
                self.sync_chat(chat or "muse-main", session, full=False,
                               locked=True)
            return sent
        finally:
            if subscription[0] is not None:
                connection.cancel(subscription[0])


# --- Hanabi's loopback server -----------------------------------------------


class Handler(BaseHTTPRequestHandler):
    config = None
    client = None
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _json(self, status, document):
        raw = json.dumps(document).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def _refuse_page(self):
        if self.headers.get("Origin"):
            self._json(403, {"error": {
                "message": "this bridge only answers Hanabi on this Mac",
                "type": "invalid_request_error"}})
            return True
        return False

    def _widget_state(self, path, method):
        """GET or PUT /widgets/<id>/state, loopback and page-free.

        The app writes its own local file first and calls this to carry the
        save to Muse's machine. A 403 from there isn't a failure here: the
        answer says ``synced: false`` and the state stays on this Mac.
        """
        if self._refuse_page():
            return True
        match = re.fullmatch(r"/widgets/([^/]+)/state/?", path)
        if not match:
            return False
        widget_id = urllib.parse.unquote(match.group(1))
        query = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
        key = (query.get("key") or [""])[0]
        if method == "GET":
            held = read_widget_state(self.config, widget_id, key)
            if held is None:
                self._json(404, {"error": {"message": "no state for that widget here"}})
            else:
                self._json(200, {"widget_id": widget_id,
                                 "version": held.get("version", 0),
                                 "state": held.get("state", {})})
            return True
        try:
            length = int(self.headers.get("Content-Length") or 0)
            if length > WIDGET_STATE_CAP + 4096:
                raise ValueError
            body = json.loads(self.rfile.read(length) or b"{}")
            state = body.get("state") if isinstance(body, dict) else None
            if not isinstance(state, dict):
                raise ValueError
        except (ValueError, OSError):
            self._json(400, {"error": {"message": "send a state object"}})
            return True
        version = body.get("base_version") or body.get("version") or 0
        document = write_widget_state(self.config, widget_id, state,
                                      body.get("key") or key, version)
        if document is None:
            self._json(413, {"error": {"message": "that state is too large"}})
            return True
        synced, status = (False, 0)
        if self.client is not None and getattr(self.client, "connection", None):
            synced, status = self.client.push_widget_state(
                widget_id, state, version)
        self._json(200, {"ok": True, "widget_id": widget_id, "state": state,
                         "synced": synced, "upstream_status": status})
        return True

    def do_PUT(self):
        path = urllib.parse.urlparse(self.path).path
        if not self._widget_state(path, "PUT"):
            self._json(404, {"error": {"message": "no such address here"}})

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        if path.startswith("/widgets/") and self._widget_state(path, "GET"):
            return
        if path == "/spaces" or path.startswith("/spaces/"):
            self._space(path)
            return
        if self._refuse_page():
            return
        path = path.rstrip("/") or "/"
        if path == "/health":
            self._json(200, {
                "ok": True, "service": SERVICE,
                "connected": bool(self.client.connection
                                  and not self.client.connection.dead),
                "registered": bool(self.client.connection
                                   and self.client.connection.registered.is_set()),
                "importing": self.client.importing,
                "spaces": len(self.client.state.get("spaces", {}))})
        elif path in ("/v1/models", "/models"):
            self.client.refresh_if_stale()
            self._json(200, {"object": "list", "data": [
                {"id": MODEL, "object": "model", "owned_by": "muse.ai"}]})
        else:
            self._json(404, {"error": {"message": "no such address here",
                                       "type": "invalid_request_error"}})

    def _space(self, path):
        origin = self.headers.get("Origin") or ""
        own = "http://127.0.0.1:%d" % self.config.port
        if origin and origin != own:
            self._json(403, {"error": {"message": "Spaces only load their "
                                                  "own files here"}})
            return
        rest = urllib.parse.unquote(path[7:]).strip("/")
        if not rest:
            rows = "".join(
                '<li><a href="/spaces/%s/index.html">%s</a></li>'
                % (urllib.parse.quote(slug), html.escape(name))
                for slug, name in sorted(
                    self.client.state.get("spaces", {}).items(),
                    key=lambda held: held[1].lower()))
            raw = ("<!doctype html><meta charset=utf-8><title>Muse Spaces"
                   "</title><h1>Muse Spaces</h1>"
                   + ("<ul>%s</ul>" % rows if rows else
                      "<p>No finished Spaces are in the imported history "
                      "yet.</p>")).encode()
            kind = "text/html; charset=utf-8"
        else:
            slug, _, name = rest.partition("/")
            name = name or "index.html"
            try:
                raw = self.client.space_file(slug, name)
            except HttpStatus:
                self._json(404, {"error": {"message": "that Space file "
                                                      "isn't there"}})
                return
            except BridgeError as error:
                self._json(502, {"error": {"message": str(error)}})
                return
            kind = mimetypes.guess_type(name)[0] or "application/octet-stream"
            if name.endswith((".js", ".mjs")):
                kind = "text/javascript"
            elif name.endswith(".wasm"):
                kind = "application/wasm"
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-cache")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(raw)

    def do_POST(self):
        if self._refuse_page():
            return
        path = urllib.parse.urlparse(self.path).path.rstrip("/")
        if path == "/refresh":
            # Started, not finished. `make muse` asks this of a bridge
            # that's already running and then opens Hanabi, so answering
            # after the import would put the whole fetch back in front of
            # the window this route exists to keep clear.
            started = self.client.import_in_background(print, full=True)
            self._json(202, {"ok": True, "importing": True,
                             "started": started,
                             "spaces": len(self.client.state.get("spaces", {}))})
            return
        if path not in ("/v1/chat/completions", "/chat/completions"):
            self._json(404, {"error": {"message": "no such address here",
                                       "type": "invalid_request_error"}})
            return
        if "application/json" not in (self.headers.get("Content-Type") or ""):
            self._json(415, {"error": {"message": "send JSON",
                                       "type": "invalid_request_error"}})
            return
        try:
            length = int(self.headers.get("Content-Length") or 0)
            if length > 8 << 20:
                raise ValueError
            body = json.loads(self.rfile.read(length) or b"{}")
            if not isinstance(body, dict):
                raise ValueError
        except (ValueError, OSError):
            self._json(400, {"error": {"message": "the request wasn't JSON",
                                       "type": "invalid_request_error"}})
            return
        model = str(body.get("model") or MODEL)
        if body.get("stream") is True:
            self._stream(body, model)
            return
        try:
            reply = self.client.chat(body, lambda text: None)
        except BridgeError as error:
            self._json(502, {"error": {"message": str(error),
                                       "type": "upstream_error"}})
            return
        self._json(200, {
            "id": "chatcmpl-" + secrets.token_hex(8),
            "object": "chat.completion", "created": int(time.time()),
            "model": model,
            "choices": [{"index": 0, "finish_reason": "stop",
                         "message": {"role": "assistant",
                                     "content": reply}}]})

    def _stream(self, body, model):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache, no-transform")
        self.send_header("Connection", "close")
        self.end_headers()
        ident, created = "chatcmpl-" + secrets.token_hex(8), int(time.time())
        sent, last = [""], [time.monotonic()]

        def write(text):
            try:
                self.wfile.write(text.encode())
                self.wfile.flush()
            except OSError:
                raise ClientGone()
            last[0] = time.monotonic()

        def frame(delta, finish=None):
            return "data: %s\n\n" % json.dumps({
                "id": ident, "object": "chat.completion.chunk",
                "created": created, "model": model,
                "choices": [{"index": 0, "delta": delta,
                             "finish_reason": finish}]})

        def on_text(whole):
            piece = whole[len(sent[0]):]
            sent[0] = whole
            if piece:
                write(frame({"content": piece}))

        def tick():
            if time.monotonic() - last[0] > 5:
                write(": still working\n\n")

        try:
            write(frame({"role": "assistant"}))
            self.client.chat(body, on_text, tick)
            write(frame({}, "stop"))
            write("data: [DONE]\n\n")
        except ClientGone:
            pass
        except BridgeError as error:
            with contextlib.suppress(ClientGone):
                write("data: %s\n\n" % json.dumps({"error": {
                    "message": str(error), "type": "upstream_error"}}))
                write("data: [DONE]\n\n")


def serve(config, client=None):
    Handler.config = config
    Handler.client = client or Client(config)
    server = ThreadingHTTPServer(("127.0.0.1", config.port), Handler)
    server.daemon_threads = True
    config.port = server.server_address[1]
    return server


def healthy(config):
    try:
        with urllib.request.urlopen(
                "http://127.0.0.1:%d/health" % config.port, timeout=2) as r:
            return json.loads(r.read().decode()).get("service") == SERVICE
    except (OSError, ValueError, urllib.error.URLError):
        return False


def main(argv):
    config = Config()
    try:
        if "--pair" in argv:
            pair(config)
            return 0
        client = Client(config)
        if "--sync" in argv:
            # Asked for by name, so it finishes before it answers.
            client.connect()
            client.sync(print)
            client.close()
            return 0
        # The server first, the import behind it. /health is what
        # `make muse` waits for, and it now means "Hanabi can talk to this
        # bridge" rather than "Muse has finished telling us everything".
        server = serve(config, client)
        client.import_in_background(print, full=True)

        client.start_live()
        def refresh_loop():
            while True:
                time.sleep(120)
                # Subscriptions do the real work. This slower pass catches a
                # chat Muse started elsewhere and any line that died quietly.
                client.import_in_background(full=True)
        threading.Thread(target=refresh_loop, daemon=True).start()
        print("==> muse gadget bridge: %s (Spaces at "
              "http://127.0.0.1:%d/spaces/)" % (config.base_url, config.port),
              flush=True)
        with contextlib.suppress(KeyboardInterrupt):
            server.serve_forever()
        client.close()
        return 0
    except BridgeError as error:
        print("muse gadget bridge: %s" % error, file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
