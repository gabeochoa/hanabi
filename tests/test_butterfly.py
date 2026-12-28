"""Butterfly against real loopback servers, because the seams are the point.

A fake provider that only returns dictionaries can't say whether a streamed
reply actually streamed, whether a forward proxy kept its bytes, or whether
a second Butterfly folded in without carrying its own remotes along. These
tests run the real daemon, real HTTP servers behind it and a real TCP echo
server where the journal proxy would be, and they read the discovery
document with the same limits the client's parser applies.
"""

import http.client
import json
import os
import re
import select
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import butterfly  # noqa: E402

KEY = "sk-test-key-that-must-not-travel-1234567890"
TOP_KEYS = {"default_endpoint", "endpoints", "layout_file", "stores",
            "web_panels", "chat_providers", "theme", "background_kind",
            "shader_preset", "text_scale", "icon_theme", "per_thread_themes"}
SOCKET_KEYS = {"id", "name", "type", "web_base_url", "host", "mint_host",
               "verifier", "app_id", "proxy_host", "proxy_port",
               "validity_secs", "web_origin", "web_verifier",
               "credential_kind", "credential_header", "auth_cookie",
               "csrf_header", "app_id_header", "app_id_state_header",
               "error_code_header", "mint_path", "wire_names", "wire_aliases",
               "wire_prefixes", "wire_tokens", "wire_queries",
               "link_preview_urls", "file_image_path"}
CHAT_KEYS = {"id", "name", "kind", "base_url", "api_key", "api_key_env",
             "model", "models", "send_chat_id"}


class FakeProvider:
    """An OpenAI-shaped server (and a Muse bridge's extra routes) that
    remembers exactly what reached it."""

    def __init__(self):
        self.requests = []
        self.release = threading.Event()
        self.first_sent = threading.Event()
        fake = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def _send(self, status, raw, kind="application/json"):
                self.send_response(status)
                self.send_header("Content-Type", kind)
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

            def _handle(self):
                length = int(self.headers.get("Content-Length") or 0)
                body = self.rfile.read(length) if length else b""
                fake.requests.append({
                    "method": self.command, "path": self.path,
                    "headers": dict(self.headers), "body": body})
                path = self.path.split("?")[0]
                if path == "/v1/models":
                    self._send(200, json.dumps({"object": "list", "data": [
                        {"id": "big-one"}, {"id": "fast-one"}]}).encode())
                elif path == "/spaces/demo/index.html":
                    self._send(200, b"<h1>Demo Space</h1>", "text/html")
                elif path == "/widgets/w1/state":
                    self._send(200, json.dumps(
                        {"widget_id": "w1", "version": 3, "state": {}}).encode())
                elif path == "/v1/chat/completions":
                    document = json.loads(body or b"{}")
                    model = document.get("model")
                    if model == "boom":
                        # A careless server echoes the key it refused.
                        self._send(429, json.dumps({"error": {
                            "message": "the key %s is out of credit"
                                       % (self.headers.get("Authorization") or ""),
                            "type": "rate_limit"}}).encode())
                    elif model == "stream":
                        self.send_response(200)
                        self.send_header("Content-Type", "text/event-stream")
                        self.send_header("Transfer-Encoding", "chunked")
                        self.end_headers()
                        first = (b'data: {"choices":[{"delta":{"content":'
                                 b'"first words arrive early"}}]}\n\n')
                        self.wfile.write(b"%x\r\n" % len(first) + first + b"\r\n")
                        self.wfile.flush()
                        fake.first_sent.set()
                        fake.release.wait(timeout=10)
                        rest = b"data: [DONE]\n\n"
                        self.wfile.write(b"%x\r\n" % len(rest) + rest + b"\r\n0\r\n\r\n")
                        self.wfile.flush()
                    else:
                        self._send(200, json.dumps({
                            "id": "chatcmpl-1", "object": "chat.completion",
                            "model": model, "choices": [{
                                "index": 0, "finish_reason": "stop",
                                "message": {"role": "assistant",
                                            "content": "hello from the fake"}}]}).encode())
                else:
                    self._send(404, b'{"error":{"message":"no such route"}}')

            do_GET = do_POST = do_PUT = _handle

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    @property
    def base_url(self):
        return "http://127.0.0.1:%d/v1" % self.port

    def last(self, path):
        return [r for r in self.requests if r["path"].split("?")[0] == path][-1]

    def stop(self):
        self.release.set()
        self.server.shutdown()
        self.server.server_close()


class EchoServer:
    """The upstream proxy's stand-in: it keeps every byte and answers with
    bytes of its own, so a translation anywhere would show."""

    def __init__(self, answer=b""):
        self.received = []
        self.answer = answer
        self.socket = socket.socket()
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.socket.bind(("127.0.0.1", 0))
        self.socket.listen(8)
        self.socket.settimeout(0.2)
        self.port = self.socket.getsockname()[1]
        self._closed = threading.Event()
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        while not self._closed.is_set():
            try:
                client, _ = self.socket.accept()
            except (socket.timeout, OSError):
                continue
            threading.Thread(target=self._carry, args=(client,), daemon=True).start()

    def _carry(self, client):
        held = b""
        while True:
            try:
                data = client.recv(65536)
            except OSError:
                break
            if not data:
                break
            held += data
            client.sendall(data[::-1] if not self.answer else self.answer)
            if self.answer:
                break
        self.received.append(held)
        client.close()

    def stop(self):
        self._closed.set()
        self.socket.close()


class RawServer:
    """A port that misbehaves on purpose: it hangs, talks garbage, or
    closes. Diagnosis has to tell these apart, so the tests need the real
    sockets rather than a dictionary claiming they happened."""

    def __init__(self, mode):
        self.mode = mode
        self.socket = socket.socket()
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.socket.bind(("127.0.0.1", 0))
        self.socket.listen(8)
        self.socket.settimeout(0.2)
        self.port = self.socket.getsockname()[1]
        self._closed = threading.Event()
        threading.Thread(target=self._serve, daemon=True).start()

    @property
    def url(self):
        return "http://127.0.0.1:%d" % self.port

    def _serve(self):
        while not self._closed.is_set():
            try:
                client, _ = self.socket.accept()
            except (socket.timeout, OSError):
                continue
            threading.Thread(target=self._carry, args=(client,), daemon=True).start()

    def _carry(self, client):
        try:
            if self.mode == "garbage":
                client.sendall(b"HELLO THIS IS A PRINTER\r\n\r\n")
            elif self.mode == "hang":
                self._closed.wait(timeout=30)
            # "close" does exactly that
        except OSError:
            pass
        finally:
            client.close()

    def stop(self):
        self._closed.set()
        self.socket.close()


def free_port():
    held = socket.socket()
    held.bind(("127.0.0.1", 0))
    port = held.getsockname()[1]
    held.close()
    return port


def request(url, method, path, body=None, headers=None):
    parts = url.split("://", 1)[1]
    host, _, port = parts.partition(":")
    connection = http.client.HTTPConnection(host, int(port), timeout=10)
    raw = None
    held = {"Accept": "application/json"}
    if body is not None:
        raw = body if isinstance(body, bytes) else json.dumps(body).encode()
        held["Content-Type"] = "application/json"
    held.update(headers or {})
    try:
        connection.request(method, path, body=raw, headers=held)
        answer = connection.getresponse()
        return answer.status, dict(answer.getheaders()), answer.read()
    finally:
        connection.close()


def document(url, method="GET", path="/api/butterfly/settings", **extra):
    status, _, raw = request(url, method, path, **extra)
    return status, json.loads(raw or b"{}")


class ButterflyTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir="/tmp")
        self.root = Path(self.tmp.name)
        self.closables = []
        self.counter = 0

    def tearDown(self):
        for held in reversed(self.closables):
            held.stop()
        self.tmp.cleanup()

    def fake(self):
        held = FakeProvider()
        self.closables.append(held)
        return held

    def echo(self, answer=b""):
        held = EchoServer(answer)
        self.closables.append(held)
        return held

    def directory(self, providers=()):
        self.counter += 1
        held = self.root / ("providers-%d" % self.counter)
        held.mkdir()
        for row in providers:
            (held / (row["id"] + ".json")).write_text(json.dumps(row))
        return held

    def daemon(self, providers=(), settings=None, **extra):
        directory = extra.pop("directory", None) or self.directory(providers)
        options = {"listen": ("127.0.0.1", 0), "proxy_listen": ("127.0.0.1", 0),
                   "name": "desk"}
        options.update(extra)
        held = butterfly.Butterfly(str(directory), settings_path=settings, **options)
        held.start()
        self.closables.append(held)
        return held

    def chat(self, fake, **extra):
        row = {"id": "ollama", "name": "Ollama", "kind": "openai_compat",
               "base_url": fake.base_url, "model": "big-one",
               "models": ["big-one", "fast-one"], "api_key_env": "BUTTERFLY_TEST_KEY"}
        row.update(extra)
        return row

    def journal(self, echo, **extra):
        row = {"id": "live", "name": "Live", "kind": "pelican",
               "type": "journal", "host": "socket.example.com",
               "mint_host": "mint.example.local", "verifier": "service:example",
               "app_id": "1234567890123456", "proxy_host": "127.0.0.1",
               "proxy_port": echo.port,
               "wire_names": {"hello": "greeting"}}
        row.update(extra)
        return row

    def assert_parser_shape(self, settings):
        """The limits parse_backend_settings applies, checked as a client
        would meet them: unknown keys refuse rows or the whole document."""
        self.assertLessEqual(set(settings), TOP_KEYS)
        if "endpoints" in settings:
            self.assertTrue(settings["endpoints"], "an empty array refuses the file")
            ids = set()
            for row in settings["endpoints"]:
                own = SOCKET_KEYS if row["type"] == "journal" else {
                    "id", "name", "type", "web_base_url", "base_url", "token"}
                self.assertLessEqual(set(row), own)
                self.assertRegex(row["id"], r"^[A-Za-z0-9._-]{1,64}$")
                self.assertNotIn(row["id"], ids | {"mock", "environment", "default"})
                self.assertLessEqual(len(row["name"].encode()), 80)
                ids.add(row["id"])
            self.assertIn(settings["default_endpoint"], ids | {"mock"})
        else:
            self.assertNotIn("default_endpoint", settings)
        chat = settings.get("chat_providers", [])
        self.assertLessEqual(len(chat), 32)
        seen = set()
        for row in chat:
            self.assertLessEqual(set(row), CHAT_KEYS)
            self.assertNotIn("api_key", row)
            self.assertNotIn("api_key_env", row)
            self.assertEqual(row["kind"], "openai_compat")
            self.assertRegex(row["id"], r"^[A-Za-z0-9._-]{1,64}$")
            self.assertNotIn(row["id"], seen)
            seen.add(row["id"])
            self.assertLessEqual(len(row["name"].encode()), 120)
            self.assertTrue(row.get("model") or row.get("models"))
            self.assertNotIn("?", row["base_url"])
            self.assertNotIn("@", row["base_url"])
            if row.get("send_chat_id"):
                self.assertTrue(re.match(r"http://(127\.|localhost|\[::1\])",
                                         row["base_url"]))


class Configuration(ButterflyTest):
    def test_the_four_kinds_load_and_muse_keeps_its_defaults(self):
        fake, echo = self.fake(), self.echo()
        held = self.daemon([
            {"id": "muse", "name": "Muse", "kind": "muse"},
            self.chat(fake), self.journal(echo),
            {"id": "studio", "name": "Studio", "kind": "butterfly_remote",
             "url": "http://127.0.0.1:9"}])
        status, health = document(held.url, path="/api/butterfly/health")
        self.assertEqual(status, 200)
        self.assertEqual(health["providers"], 4)
        muse = held.config.by_id("muse").row
        self.assertEqual(muse["base_url"], "http://127.0.0.1:18610/v1")
        self.assertEqual(muse["model"], "muse-spark")
        self.assertTrue(muse["send_chat_id"])

    def test_a_bad_file_drops_alone_and_says_why_without_a_value(self):
        fake = self.fake()
        directory = self.directory([self.chat(fake)])
        (directory / "torn.json").write_text('{"id": "torn", ')
        (directory / "wrong.json").write_text(json.dumps(
            {"id": "wrong", "name": "Wrong", "kind": "openai_compat",
             "base_url": "https://user:%s@example.com/v1" % KEY, "model": "m"}))
        (directory / "odd.json").write_text(json.dumps(
            {"id": "odd", "name": "Odd", "kind": "carrier_pigeon"}))
        (directory / "notes.txt").write_text("not a provider")
        held = self.daemon(directory=directory)
        _, settings = document(held.url)
        self.assertEqual([r["id"] for r in settings["chat_providers"]], ["ollama"])
        _, listing = document(held.url, path="/api/butterfly/providers")
        problems = {r["id"]: r for r in listing["providers"] if not r["ok"]}
        self.assertEqual(set(problems), {"torn", "wrong", "odd"})
        self.assertNotIn(KEY, json.dumps(listing))

    def test_a_dropped_in_file_is_live_on_the_next_request(self):
        fake = self.fake()
        directory = self.directory()
        held = self.daemon(directory=directory)
        _, settings = document(held.url)
        self.assertEqual(settings, {})
        (directory / "ollama.json").write_text(json.dumps(self.chat(fake)))
        _, settings = document(held.url)
        self.assertEqual(settings["chat_providers"][0]["id"], "ollama")
        # An edit, then a removal, each seen without a reload call.
        (directory / "ollama.json").write_text(json.dumps(
            self.chat(fake, name="Renamed models", model="fast-one")))
        _, settings = document(held.url)
        self.assertEqual(settings["chat_providers"][0]["model"], "fast-one")
        (directory / "ollama.json").unlink()
        _, health = document(held.url, path="/api/butterfly/health")
        self.assertEqual(health["providers"], 0)
        # And the explicit reload answers with the service list.
        (directory / "ollama.json").write_text(json.dumps(self.chat(fake)))
        status, listing = document(held.url, "POST", "/api/butterfly/reload", body={})
        self.assertEqual(status, 200)
        self.assertEqual([r["id"] for r in listing["providers"]], ["ollama"])

    def test_the_legacy_file_folds_in_and_the_folder_wins_a_shared_id(self):
        fake, echo = self.fake(), self.echo()
        settings_path = self.root / ".settings.json"
        settings_path.write_text(json.dumps({
            "default_endpoint": "live",
            "layout_file": "~/layout.json",
            "theme": "night", "text_scale": 1.1,
            "per_thread_themes": {"t1": "day"},
            "endpoints": [
                {k: v for k, v in self.journal(echo).items() if k != "kind"},
                {"id": "local-http", "name": "Local HTTP", "type": "http",
                 "base_url": "http://127.0.0.1:8787", "token": "http-token"},
                {"id": "broken", "name": "Broken", "type": "journal",
                 "host": "https://not-a-bare-host.example.com/x",
                 "mint_host": "mint.example.local", "verifier": "s"}],
            "chat_providers": [
                {"id": "muse", "name": "Muse", "kind": "openai_compat",
                 "base_url": fake.base_url, "model": "muse-spark",
                 "send_chat_id": True},
                {"id": "ollama", "name": "Old Ollama", "kind": "openai_compat",
                 "base_url": "http://127.0.0.1:9/v1", "model": "stale"}],
            "web_panels": [{"id": "notes", "name": "Notes",
                            "url": "https://notes.example.com/",
                            "placement": "panel", "width": 920}],
            "stores": [{"url": "https://store.example.com", "token": "store-token"},
                       {"url": "http://store.example.com/"}]}))
        held = self.daemon([self.chat(fake)], settings=str(settings_path))
        _, settings = document(held.url)
        self.assert_parser_shape(settings)
        self.assertEqual(settings["default_endpoint"], "live")
        self.assertEqual(settings["theme"], "night")
        self.assertEqual(settings["layout_file"], "~/layout.json")
        self.assertEqual(settings["web_panels"][0]["id"], "notes")
        # The plain-http store would refuse the client's whole document.
        self.assertEqual(len(settings["stores"]), 1)
        self.assertNotIn("appearance", settings)
        self.assertEqual([e["id"] for e in settings["endpoints"]],
                         ["live", "local-http"])
        self.assertEqual(settings["endpoints"][1]["base_url"], "http://127.0.0.1:8787")
        rows = {r["id"]: r for r in settings["chat_providers"]}
        self.assertEqual(rows["ollama"]["name"], "Ollama")       # the folder won
        self.assertEqual(rows["ollama"]["model"], "big-one")
        self.assertTrue(rows["muse"]["send_chat_id"])
        _, listing = document(held.url, path="/api/butterfly/providers")
        kinds = {r["id"]: (r["kind"], r["source"], r["ok"]) for r in listing["providers"]}
        self.assertEqual(kinds["muse"], ("muse", "legacy", True))
        self.assertEqual(kinds["broken"][2], False)

    def test_discovery_is_only_what_the_parser_accepts(self):
        fake, echo = self.fake(), self.echo()
        held = self.daemon([{"id": "muse", "name": "Muse", "kind": "muse",
                             "base_url": fake.base_url},
                            self.journal(echo)])
        _, settings = document(held.url)
        self.assert_parser_shape(settings)
        self.assertNotIn("butterfly", settings)
        endpoint = settings["endpoints"][0]
        self.assertEqual(endpoint["proxy_port"], held._proxies["live"].address[1])
        self.assertNotEqual(endpoint["proxy_port"], echo.port)
        self.assertEqual(endpoint["wire_names"], {"hello": "greeting"})
        self.assertTrue(settings["chat_providers"][0]["base_url"].endswith("/p/muse/v1"))
        # One request can still carry both, for a client that strips the key.
        _, both = document(held.url, path="/api/butterfly/settings?butterfly=1")
        self.assertEqual(both["butterfly"]["providers_dir"], held.providers_dir)

    def test_a_private_network_origin_keeps_the_row_and_drops_the_chat_id(self):
        fake = self.fake()
        held = self.daemon([{"id": "muse", "name": "Muse", "kind": "muse",
                             "base_url": fake.base_url}])
        settings = held.settings_document("http://100.64.0.5:18620")
        row = settings["chat_providers"][0]
        self.assertEqual(row["base_url"], "http://100.64.0.5:18620/p/muse/v1")
        self.assertNotIn("send_chat_id", row)

    def test_validation_refuses_what_would_cost_the_whole_document(self):
        for row in (
                {"id": "../else", "name": "X", "kind": "muse"},
                {"id": "mock", "name": "X", "kind": "muse"},
                {"id": "x", "name": "X", "kind": "openai_compat",
                 "base_url": "https://models.example.com/v1", "model": "m",
                 "send_chat_id": True},
                {"id": "x", "name": "X", "kind": "openai_compat",
                 "base_url": "https://models.example.com/v1", "model": "m",
                 "api_key": "a", "api_key_env": "B"},
                {"id": "x", "name": "x" * 81, "kind": "pelican", "type": "http",
                 "base_url": "http://127.0.0.1:8787"},
                {"id": "x", "name": "X", "kind": "pelican", "type": "http",
                 "base_url": "http://127.0.0.1:8787", "host": "example.com"}):
            with self.assertRaises(butterfly.Refusal):
                butterfly.validate_provider(row)

    def test_a_secret_split_across_chunks_is_still_cut_out(self):
        redactor = butterfly.Redactor([KEY])
        out = redactor.feed(b"the key is " + KEY[:17].encode())
        out += redactor.feed(KEY[17:].encode() + b", sorry")
        out += redactor.feed(b"", final=True)
        self.assertNotIn(KEY.encode(), out)
        self.assertIn(b"[key]", out)


class Proxying(ButterflyTest):
    def test_completions_carry_the_key_out_and_nothing_else(self):
        fake = self.fake()
        held = self.daemon([self.chat(fake)])
        with mock.patch.dict(os.environ, {"BUTTERFLY_TEST_KEY": KEY}):
            status, _, raw = request(
                held.url, "POST", "/p/ollama/v1/chat/completions",
                body={"model": "big-one", "hanabi_chat": "c1",
                      "messages": [{"role": "user", "content": "hi"}]},
                headers={"Authorization": "Bearer the-clients-own-token"})
        self.assertEqual(status, 200)
        self.assertIn("hello from the fake", json.loads(raw)["choices"][0]["message"]["content"])
        reached = fake.last("/v1/chat/completions")
        self.assertEqual(reached["headers"]["Authorization"], "Bearer " + KEY)
        self.assertNotIn("Origin", reached["headers"])
        # A hosted-shaped provider never learns how Hanabi files a chat.
        self.assertNotIn("hanabi_chat", json.loads(reached["body"]))
        self.assertNotIn(KEY.encode(), raw)

    def test_a_streamed_reply_arrives_before_the_server_finishes_it(self):
        fake = self.fake()
        held = self.daemon([self.chat(fake)])
        with mock.patch.dict(os.environ, {"BUTTERFLY_TEST_KEY": KEY}):
            host, port = held.tcp_address
            client = socket.create_connection((host, port), timeout=10)
            body = json.dumps({"model": "stream", "stream": True,
                               "messages": []}).encode()
            client.sendall(
                b"POST /p/ollama/v1/chat/completions HTTP/1.1\r\n"
                b"Host: 127.0.0.1:%d\r\nContent-Type: application/json\r\n"
                b"Content-Length: %d\r\nConnection: close\r\n\r\n" % (port, len(body))
                + body)
            received = b""
            while b"first words" not in received:
                ready, _, _ = select.select([client], [], [], 5)
                self.assertTrue(ready, "the first chunk was buffered somewhere")
                received += client.recv(65536)
            self.assertFalse(fake.release.is_set())
            self.assertIn(b"text/event-stream", received)
            fake.release.set()
            while True:
                data = client.recv(65536)
                if not data:
                    break
                received += data
            client.close()
        self.assertIn(b"[DONE]", received)

    def test_models_and_a_key_file(self):
        fake = self.fake()
        key_file = self.root / "provider.key"
        key_file.write_text(KEY + "\n")
        row = self.chat(fake)
        del row["api_key_env"]
        row["api_key_file"] = str(key_file)
        held = self.daemon([row])
        status, _, raw = request(held.url, "GET", "/p/ollama/v1/models")
        self.assertEqual(status, 200)
        self.assertEqual([r["id"] for r in json.loads(raw)["data"]],
                         ["big-one", "fast-one"])
        self.assertEqual(fake.last("/v1/models")["headers"]["Authorization"],
                         "Bearer " + KEY)

    def test_an_error_keeps_its_status_and_loses_the_key(self):
        fake = self.fake()
        held = self.daemon([self.chat(fake)])
        with mock.patch.dict(os.environ, {"BUTTERFLY_TEST_KEY": KEY}):
            status, headers, raw = request(
                held.url, "POST", "/p/ollama/v1/chat/completions",
                body={"model": "boom", "messages": []})
        self.assertEqual(status, 429)
        self.assertNotIn(KEY.encode(), raw)
        self.assertIn(b"out of credit", raw)
        self.assertIn(b"[key]", raw)

    def test_the_muse_bridge_keeps_its_chat_id_spaces_and_widget_state(self):
        fake = self.fake()
        held = self.daemon([{"id": "muse", "name": "Muse", "kind": "muse",
                             "base_url": fake.base_url}])
        request(held.url, "POST", "/p/muse/v1/chat/completions",
                body={"model": "muse-spark", "hanabi_chat": "c7", "messages": []})
        reached = fake.last("/v1/chat/completions")
        self.assertEqual(json.loads(reached["body"])["hanabi_chat"], "c7")
        # The client derives these from the base address, so Butterfly has
        # to be standing where the bridge used to be.
        status, _, raw = request(held.url, "GET", "/p/muse/spaces/demo/index.html",
                                 headers={"Origin": held.url})
        self.assertEqual((status, raw), (200, b"<h1>Demo Space</h1>"))
        self.assertNotIn("Origin", fake.last("/spaces/demo/index.html")["headers"])
        status, _, _ = request(held.url, "PUT", "/p/muse/widgets/w1/state",
                               body={"state": {"done": True}})
        self.assertEqual(status, 200)
        self.assertEqual(fake.last("/widgets/w1/state")["method"], "PUT")

    def test_a_web_page_and_an_unknown_provider_get_plain_refusals(self):
        fake = self.fake()
        held = self.daemon([self.chat(fake)])
        status, _, _ = request(held.url, "POST", "/p/ollama/v1/chat/completions",
                               body={"model": "big-one"},
                               headers={"Origin": "https://page.example.com"})
        self.assertEqual(status, 403)
        self.assertEqual(fake.requests, [])
        status, _, raw = request(held.url, "GET", "/p/nobody/v1/models")
        self.assertEqual(status, 404)
        self.assertIn("no chat provider", json.loads(raw)["error"]["message"])

    def test_a_provider_that_is_down_answers_without_its_address(self):
        held = self.daemon([{"id": "gone", "name": "Gone", "kind": "openai_compat",
                             "base_url": "http://127.0.0.1:9/v1", "model": "m",
                             "api_key": KEY}])
        status, _, raw = request(held.url, "GET", "/p/gone/v1/models")
        self.assertEqual(status, 502)
        self.assertNotIn(KEY.encode(), raw)
        self.assertNotIn(b"127.0.0.1:9", raw)


class Federation(ButterflyTest):
    def test_a_remote_folds_in_one_hop_deep(self):
        fake, far_fake, echo = self.fake(), self.fake(), self.echo()
        far = self.daemon([{"id": "far", "name": "Far models",
                            "kind": "openai_compat", "base_url": far_fake.base_url,
                            "model": "big-one"}], name="far")
        studio = self.daemon(
            [self.chat(fake), self.journal(echo),
             {"id": "far", "name": "Far", "kind": "butterfly_remote",
              "url": far.url}],
            name="studio", token="studio-token")
        held = self.daemon(
            [{"id": "studio", "name": "Studio", "kind": "butterfly_remote",
              "url": studio.url, "token_env": "BUTTERFLY_STUDIO_TOKEN"}],
            name="desk")
        with mock.patch.dict(os.environ, {"BUTTERFLY_TEST_KEY": KEY,
                                          "BUTTERFLY_STUDIO_TOKEN": "studio-token"}):
            _, settings = document(held.url)
            self.assert_parser_shape(settings)
            rows = {r["id"]: r for r in settings["chat_providers"]}
            self.assertEqual(set(rows), {"studio--ollama"})
            self.assertEqual(rows["studio--ollama"]["name"], "Studio · Ollama")
            self.assertTrue(rows["studio--ollama"]["base_url"].startswith(held.url))
            endpoint = settings["endpoints"][0]
            self.assertEqual(endpoint["id"], "studio--live")
            self.assertEqual(endpoint["name"], "Studio · Live")
            # Its proxy still points at the studio Butterfly, not at us.
            self.assertEqual(endpoint["proxy_port"], studio._proxies["live"].address[1])
            status, _, raw = request(
                held.url, "POST", "/p/studio--ollama/v1/chat/completions",
                body={"model": "big-one", "messages": []})
            self.assertEqual(status, 200)
            self.assertNotIn(KEY.encode(), raw)
            _, listing = document(held.url, path="/api/butterfly/providers")
        # The key was injected on the studio, the only machine that holds it.
        self.assertEqual(fake.last("/v1/chat/completions")["headers"]["Authorization"],
                         "Bearer " + KEY)
        detail = [r for r in listing["providers"] if r["id"] == "studio"][0]["detail"]
        self.assertIn("one hop", detail)

    def test_a_remote_that_is_down_leaves_the_local_services_working(self):
        fake = self.fake()
        held = self.daemon([self.chat(fake),
                            {"id": "studio", "name": "Studio",
                             "kind": "butterfly_remote", "url": "http://127.0.0.1:9"}])
        _, settings = document(held.url)
        self.assertEqual([r["id"] for r in settings["chat_providers"]], ["ollama"])
        _, listing = document(held.url, path="/api/butterfly/providers")
        studio = [r for r in listing["providers"] if r["id"] == "studio"][0]
        self.assertFalse(studio["ok"])
        self.assertIn("refused the connection", studio["detail"])


class Transports(ButterflyTest):
    def test_the_unix_socket_serves_the_same_handler(self):
        fake = self.fake()
        socket_path = str(self.root / "b.sock")
        held = self.daemon([self.chat(fake)], socket_path=socket_path)
        self.assertEqual(stat.S_IMODE(os.stat(socket_path).st_mode), 0o600)
        connection = butterfly._UnixConnection(socket_path)
        connection.request("GET", "/api/butterfly/settings")
        answer = connection.getresponse()
        settings = json.loads(answer.read())
        connection.close()
        self.assertEqual(answer.status, 200)
        # A socket client still gets a TCP address a chat client can dial.
        self.assertTrue(settings["chat_providers"][0]["base_url"].startswith(held.url))
        connection = butterfly._UnixConnection(socket_path)
        connection.request("POST", "/api/butterfly/reload", body=b"{}",
                           headers={"Content-Type": "application/json"})
        self.assertEqual(connection.getresponse().status, 200)
        connection.close()

    def test_the_pelican_proxy_carries_bytes_and_a_half_close(self):
        echo = self.echo()
        held = self.daemon([self.journal(echo)])
        _, settings = document(held.url)
        endpoint = settings["endpoints"][0]
        client = socket.create_connection(
            (endpoint["proxy_host"], endpoint["proxy_port"]), timeout=10)
        payload = bytes(range(256)) * 40 + b"\x00CONNECT example.com:443\r\n\r\n"
        client.sendall(payload)
        client.shutdown(socket.SHUT_WR)
        received = b""
        while len(received) < len(payload):
            data = client.recv(65536)
            if not data:
                break
            received += data
        client.close()
        self.assertEqual(b"".join(echo.received), payload)
        # The echo reverses each chunk it saw, so compare as a whole only
        # when the stream arrived in one piece; the length is the invariant.
        self.assertEqual(len(received), len(payload))

    def test_two_journal_providers_get_two_listeners(self):
        one, two = self.echo(b"one"), self.echo(b"two")
        held = self.daemon([self.journal(one),
                            self.journal(two, id="staging", name="Staging")])
        _, settings = document(held.url)
        ports = {e["id"]: e["proxy_port"] for e in settings["endpoints"]}
        self.assertNotEqual(ports["live"], ports["staging"])
        for ident, wanted in (("live", b"one"), ("staging", b"two")):
            with socket.create_connection(("127.0.0.1", ports[ident]), timeout=10) as client:
                client.sendall(b"hello")
                self.assertEqual(client.recv(16), wanted)

    def test_a_held_stable_port_falls_back_and_discovery_says_where(self):
        echo = self.echo()
        holder = socket.socket()
        holder.bind(("127.0.0.1", 0))
        holder.listen(1)
        self.addCleanup(holder.close)
        wanted = holder.getsockname()[1]
        held = self.daemon([self.journal(echo)], proxy_listen=("127.0.0.1", wanted))
        _, settings = document(held.url)
        self.assertNotEqual(settings["endpoints"][0]["proxy_port"], wanted)
        self.assertEqual(settings["endpoints"][0]["proxy_port"],
                         held._proxies["live"].address[1])

    def test_a_second_instance_survives_the_default_socket_being_held(self):
        socket_path = str(self.root / "shared.sock")
        first = self.daemon(socket_path=socket_path)
        second = self.daemon(socket_path=socket_path)
        self.assertIsNone(second.socket_path)
        self.assertIn("TCP alone", second.warnings[0])
        status, _ = document(second.url, path="/api/butterfly/health")
        self.assertEqual(status, 200)
        self.assertNotEqual(first.url, second.url)

    def test_a_token_guards_every_route(self):
        fake = self.fake()
        held = self.daemon([self.chat(fake)], token="the-token")
        for headers in ({}, {"Authorization": "Bearer wrong"}):
            status, _, _ = request(held.url, "GET", "/api/butterfly/health",
                                   headers=headers)
            self.assertEqual(status, 401)
            status, _, _ = request(held.url, "GET", "/p/ollama/v1/models",
                                   headers=headers)
            self.assertEqual(status, 401)
        self.assertEqual(fake.requests, [])
        status, _, _ = request(held.url, "GET", "/api/butterfly/health",
                               headers={"Authorization": "Bearer the-token"})
        self.assertEqual(status, 200)

    def test_listening_beyond_this_machine_needs_a_token(self):
        held = butterfly.Butterfly(str(self.directory()), listen=("0.0.0.0", 0),
                                   proxy_listen=("127.0.0.1", 0))
        with self.assertRaises(butterfly.Refusal) as caught:
            held.start()
        self.assertIn("--allow-open", str(caught.exception))


class Onboarding(ButterflyTest):
    def test_saving_writes_a_private_whole_file_and_it_is_live(self):
        fake = self.fake()
        directory = self.directory()
        held = self.daemon(directory=directory)
        status, listing = document(
            held.url, "POST", "/api/butterfly/providers",
            body=dict(self.chat(fake), api_key_env="BUTTERFLY_TEST_KEY"))
        self.assertEqual(status, 200)
        self.assertEqual([r["id"] for r in listing["providers"]], ["ollama"])
        written = directory / "ollama.json"
        self.assertEqual(stat.S_IMODE(written.stat().st_mode), 0o600)
        self.assertEqual(json.loads(written.read_text())["id"], "ollama")
        self.assertEqual(sorted(p.name for p in directory.iterdir()), ["ollama.json"])
        _, settings = document(held.url)
        self.assertEqual(settings["chat_providers"][0]["id"], "ollama")
        # Saving again replaces the same file, still private.
        document(held.url, "POST", "/api/butterfly/providers",
                 body=self.chat(fake, name="Renamed"))
        self.assertEqual(json.loads(written.read_text())["name"], "Renamed")
        self.assertEqual(stat.S_IMODE(written.stat().st_mode), 0o600)

    def test_saving_refuses_a_path_shaped_id_and_a_second_file_with_one_id(self):
        fake = self.fake()
        directory = self.directory()
        (directory / "by-hand.json").write_text(json.dumps(self.chat(fake)))
        held = self.daemon(directory=directory)
        for ident in ("../else", "a/b", ".hidden", "..", "with space", "mock"):
            status, answer = document(
                held.url, "POST", "/api/butterfly/providers",
                body={"id": ident, "name": "X", "kind": "muse"})
            self.assertEqual(status, 400, ident)
            self.assertFalse(answer["ok"])
        self.assertEqual(sorted(p.name for p in directory.iterdir()), ["by-hand.json"])
        status, answer = document(held.url, "POST", "/api/butterfly/providers",
                                  body=self.chat(fake, name="Another"))
        self.assertEqual(status, 400)
        self.assertIn("by-hand.json", answer["detail"])

    def test_the_test_endpoint_probes_each_kind(self):
        fake, echo = self.fake(), self.echo()
        other = self.daemon([self.chat(fake)], name="studio")
        held = self.daemon()
        cases = [
            (self.chat(fake), True, ["big-one", "fast-one"]),
            ({"id": "muse", "name": "Muse", "kind": "muse",
              "base_url": fake.base_url}, True, ["big-one", "fast-one"]),
            ({"id": "studio", "name": "Studio", "kind": "butterfly_remote",
              "url": other.url}, True, []),
            (self.journal(echo), True, []),
            ({"id": "web", "name": "Web", "kind": "pelican", "type": "http",
              "base_url": "http://127.0.0.1:%d" % fake.port}, True, []),
            ({"id": "gone", "name": "Gone", "kind": "openai_compat",
              "base_url": "http://127.0.0.1:9/v1", "model": "m",
              "api_key": KEY}, False, []),
            ({"id": "bad", "name": "Bad", "kind": "openai_compat"}, False, []),
        ]
        for row, ok, models in cases:
            status, answer = document(held.url, "POST", "/api/butterfly/test", body=row)
            self.assertEqual(status, 200, row["kind"])
            self.assertEqual(answer["ok"], ok, answer)
            self.assertEqual(answer["models"], models, answer)
            self.assertNotIn(KEY, json.dumps(answer))
            self.assertTrue(answer["detail"])


class Machines(ButterflyTest):
    def raw(self, mode):
        held = RawServer(mode)
        self.closables.append(held)
        return held

    def remote(self, ident, name, url, **extra):
        row = {"id": ident, "name": name, "kind": "butterfly_remote", "url": url}
        row.update(extra)
        return row

    def test_each_way_a_machine_can_fail_gets_its_own_answer(self):
        fake = self.fake()
        studio = self.daemon([self.chat(fake)], name="studio-real")
        guarded = self.daemon([], name="guarded", token="the-right-token")
        hang, garbage, closed = self.raw("hang"), self.raw("garbage"), self.raw("close")
        held = self.daemon([
            self.remote("studio", "Studio", studio.url),
            self.remote("guarded", "Guarded", guarded.url),
            self.remote("off", "Off", "http://127.0.0.1:%d" % free_port()),
            self.remote("stuck", "Stuck", hang.url),
            self.remote("printer", "Printer", garbage.url),
            self.remote("gone", "Gone", closed.url),
            self.remote("nowhere", "Nowhere", "http://192.0.2.1:18620"),
            self.remote("typo", "Typo", "http://no-such-machine.invalid:18620"),
        ])
        with mock.patch.object(butterfly, "_HEALTH_BUDGET", 0.5), \
                mock.patch.object(butterfly, "_REMOTE_BUDGET", 2.0):
            status, answer = document(held.url, "POST", "/api/butterfly/diagnose", body={})
        self.assertEqual(status, 200)
        machines = {m["id"] or "this": m for m in answer["machines"]}
        self.assertTrue(machines["this"]["this_machine"])
        self.assertEqual(machines["this"]["state"], "ok")
        self.assertEqual(machines["studio"]["state"], "ok")
        self.assertEqual(machines["studio"]["version"], butterfly.VERSION)
        self.assertEqual(machines["studio"]["platform"], sys.platform)
        self.assertEqual(machines["studio"]["services"], 1)
        self.assertEqual(machines["guarded"]["state"], "unauthorized")
        self.assertEqual(machines["off"]["state"], "refused")
        self.assertEqual(machines["stuck"]["state"], "timed_out")
        self.assertEqual(machines["stuck"]["phase"], "answer")
        self.assertEqual(machines["printer"]["state"], "wrong_protocol")
        self.assertEqual(machines["gone"]["state"], "closed")
        self.assertIn(machines["nowhere"]["state"], ("timed_out", "unreachable"))
        self.assertEqual(machines["nowhere"]["phase"], "connect")
        self.assertEqual(machines["typo"]["state"], "name_not_found")
        # Every attempt is named, no two share a name, and the details a
        # reader would paste somewhere hold no address and no token.
        traces = [m["trace_id"] for m in answer["machines"] if m["trace_id"]]
        self.assertEqual(len(traces), len(set(traces)))
        self.assertTrue(all(t.startswith("bf-") for t in traces))
        text = json.dumps(answer)
        self.assertNotIn("127.0.0.1", text)
        self.assertNotIn("192.0.2.1", text)
        self.assertNotIn("the-right-token", text)
        self.assertFalse(answer["machines_ok"])
        # The studio can name the same attempt: that's what a trace id is for.
        _, there = document(studio.url, path="/api/butterfly/status")
        self.assertIn(machines["studio"]["trace_id"],
                      [t["trace_id"] for t in there["traces"]])
        self.assertTrue(there["process"]["pid"])

    def test_retry_asks_again_rather_than_reading_the_cache(self):
        port = free_port()
        held = self.daemon([self.remote("studio", "Studio",
                                         "http://127.0.0.1:%d" % port)])
        _, answer = document(held.url, path="/api/butterfly/status")
        self.assertEqual(answer["machines"][1]["state"], "refused")
        # Butterfly comes up on the studio, inside the cache's lifetime.
        self.daemon([], name="studio", listen=("127.0.0.1", port))
        _, cached = document(held.url, path="/api/butterfly/status")
        self.assertEqual(cached["machines"][1]["state"], "refused")
        _, fresh = document(held.url, "POST", "/api/butterfly/diagnose",
                            body={"id": "studio"})
        self.assertEqual(fresh["machines"][1]["state"], "ok")
        self.assertNotEqual(fresh["machines"][1]["trace_id"],
                            answer["machines"][1]["trace_id"])

    def test_the_catalog_renames_re_icons_and_orders_without_touching_tokens(self):
        fake = self.fake()
        studio = self.daemon([self.chat(fake)], name="studio-real")
        other = self.daemon([], name="other-real")
        directory = self.directory([
            self.remote("studio", "Studio", studio.url, token_env="STUDIO_TOKEN"),
            self.remote("other", "Other", other.url)])
        before = (directory / "studio.json").read_text()
        held = self.daemon(directory=directory, name="desk")
        for row in ({"id": "studio", "name": "The big studio Mac", "icon": "cpu"},
                    {"this_machine": True, "name": "Desk Mac", "icon": "home"},
                    {"id": "other", "move": -1}):
            status, _ = document(held.url, "POST", "/api/butterfly/machines", body=row)
            self.assertEqual(status, 200, row)
        _, answer = document(held.url, path="/api/butterfly/status")
        self.assertEqual([m["name"] for m in answer["machines"]],
                         ["Desk Mac", "Other", "The big studio Mac"])
        self.assertEqual(answer["machines"][2]["icon"], "cpu")
        self.assertEqual(answer["machines"][2]["reported_name"], "studio-real")
        self.assertEqual(answer["name"], "Desk Mac")
        # The folded service carries the catalog name into the sidebar.
        _, settings = document(held.url)
        self.assertEqual(settings["chat_providers"][0]["name"],
                         "The big studio Mac · Ollama")
        self.assertEqual((directory / "studio.json").read_text(), before)
        catalog = directory / ".machines.json"
        self.assertEqual(stat.S_IMODE(catalog.stat().st_mode), 0o600)
        self.assertNotIn("127.0.0.1", catalog.read_text())
        # A refusal is a refusal, and a bad catalog drops its bad rows alone.
        status, _ = document(held.url, "POST", "/api/butterfly/machines",
                             body={"id": "studio", "icon": "banana"})
        self.assertEqual(status, 400)
        catalog.write_text(json.dumps({"machines": {
            "studio": {"name": "Renamed by hand", "icon": "cpu"},
            "other": {"icon": "banana"}, "ghost": {"name": "Ghost"}}}))
        _, answer = document(held.url, "POST", "/api/butterfly/diagnose", body={})
        names = {m["id"]: m["name"] for m in answer["machines"]}
        self.assertEqual(names["studio"], "Renamed by hand")
        self.assertEqual(names["other"], "Other")


class CommandLine(ButterflyTest):
    def test_the_cli_prints_a_ready_line_and_answers_status(self):
        fake = self.fake()
        directory = self.directory([self.chat(fake)])
        socket_path = str(self.root / "cli.sock")
        env = dict(os.environ)
        env.pop("HANABI_BUTTERFLY_TOKEN", None)
        env.pop("HANABI_BUTTERFLY_URL", None)
        env.pop("HANABI_SETTINGS_JSON", None)
        started = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts" / "butterfly.py"), "start",
             "--listen", "127.0.0.1:0", "--proxy-listen", "127.0.0.1:0",
             "--socket", socket_path, "--providers-dir", str(directory),
             "--settings", "none", "--name", "desk"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        try:
            ready, _, _ = select.select([started.stdout], [], [], 10)
            self.assertTrue(ready)
            line = json.loads(started.stdout.readline())
            self.assertTrue(line["ready"])
            self.assertEqual(line["providers"], ["ollama"])
            self.assertEqual(line["socket"], socket_path)
            for command in (["status", "--json"], ["providers"], ["reload"]):
                done = subprocess.run(
                    [sys.executable, str(ROOT / "scripts" / "butterfly.py"), *command,
                     "--socket", socket_path, "--listen", "127.0.0.1:9"],
                    capture_output=True, text=True, env=env, timeout=20)
                self.assertEqual(done.returncode, 0, done.stderr)
                answer = json.loads(done.stdout)
                self.assertTrue(answer["ok"], answer)
                if command[0] == "status":
                    self.assertEqual(answer["machines"][0]["state"], "ok")
                    self.assertTrue(answer["machines"][0]["this_machine"])
            human = subprocess.run(
                [sys.executable, str(ROOT / "scripts" / "butterfly.py"), "status",
                 "--socket", socket_path, "--listen", "127.0.0.1:9"],
                capture_output=True, text=True, env=env, timeout=20)
            self.assertEqual(human.returncode, 0, human.stderr)
            self.assertIn("desk", human.stdout)
            self.assertIn("ok", human.stdout)
        finally:
            started.terminate()
            started.wait(timeout=10)
            started.stdout.close()
            started.stderr.close()


if __name__ == "__main__":
    unittest.main()
