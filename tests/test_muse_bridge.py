"""The Muse bridge's decisions, without a browser anywhere near them.

scripts/muse_bridge_proof.py runs the whole loop in a real Chrome. This
file covers the parts that shouldn't need one: which conversation a
completion belongs to, what a sync may and may not overwrite, the
WebSocket framing Chrome actually sends, and who the loopback server is
willing to answer.
"""

import json
import socket
import struct
import sys
import threading
import unittest
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import muse_bridge  # noqa: E402
import run_muse  # noqa: E402


def config(**extra):
    env = {"HOME": "/tmp/hanabi-muse-test-home"}
    env.update(extra)
    return muse_bridge.Config(env)


def turn(role, text):
    return {"role": role, "content": text}


class Planning(unittest.TestCase):
    def test_a_known_chat_types_only_its_newest_message(self):
        state = {"threads": {"c1": "https://muse.ai/thread/abc"}}
        chat, url, prompt = muse_bridge.plan_turn(
            {"hanabi_chat": "c1", "messages": [
                turn("user", "Plan the garden"),
                turn("assistant", "Three containers"),
                turn("user", "And watering?")]}, state)
        self.assertEqual((chat, url, prompt),
                         ("c1", "https://muse.ai/thread/abc", "And watering?"))

    def test_a_new_chat_types_the_prompt_and_nothing_else(self):
        chat, url, prompt = muse_bridge.plan_turn(
            {"hanabi_chat": "c9", "messages": [turn("user", "Hello")]},
            {"threads": {}})
        self.assertEqual((chat, url, prompt), ("c9", None, "Hello"))

    def test_a_fork_carries_its_history_once_in_plain_words(self):
        chat, url, prompt = muse_bridge.plan_turn(
            {"hanabi_chat": "c9", "messages": [
                turn("user", "Plan the garden"),
                turn("assistant", "Three containers"),
                turn("user", "Smaller, though")]}, {"threads": {}})
        self.assertIsNone(url)
        self.assertIn("Plan the garden", prompt)
        self.assertIn("Three containers", prompt)
        self.assertTrue(prompt.endswith("Smaller, though"))

    def test_a_request_hanabi_wouldnt_write_is_refused(self):
        for body in ({"messages": []},
                     {"messages": [turn("assistant", "hi")]},
                     {"hanabi_chat": "../elsewhere",
                      "messages": [turn("user", "hi")]},
                     {"hanabi_chat": 4, "messages": [turn("user", "hi")]}):
            with self.assertRaises(muse_bridge.BridgeError):
                muse_bridge.plan_turn(body, {"threads": {}})

    def test_text_parts_read_the_same_as_a_string(self):
        _, _, prompt = muse_bridge.plan_turn(
            {"messages": [{"role": "user", "content": [
                {"type": "text", "text": "Hello "},
                {"type": "image_url", "image_url": {"url": "x"}}]}]},
            {"threads": {}})
        self.assertEqual(prompt, "Hello ")


class Syncing(unittest.TestCase):
    def test_an_import_lands_title_messages_and_next_seq(self):
        document, changed = muse_bridge.merge_chat(
            None, "Garden",
            [{"role": "user", "text": "Plan it"},
             {"role": "assistant", "text": "Three pots"}], now=100)
        self.assertTrue(changed)
        self.assertEqual(document["title"], "Garden")
        self.assertEqual([m["id"] for m in document["messages"]], [1, 2])
        self.assertEqual(document["next_seq"], 3)
        self.assertEqual(document["preview"], "Three pots")

    def test_a_longer_local_chat_stands_because_it_holds_unsent_words(self):
        held, _ = muse_bridge.merge_chat(
            None, "Garden",
            [{"role": "user", "text": "Plan it"},
             {"role": "assistant", "text": "Three pots"},
             {"role": "user", "text": "Still in the outbox"}], now=100)
        document, changed = muse_bridge.merge_chat(
            held, "Garden",
            [{"role": "user", "text": "Plan it"},
             {"role": "assistant", "text": "Three pots"}], now=200)
        self.assertFalse(changed)
        self.assertEqual(len(document["messages"]), 3)

    def test_the_same_length_stands_because_local_formatting_is_the_readers(self):
        held, _ = muse_bridge.merge_chat(
            None, "Garden", [{"role": "user", "text": "**bold** please"}],
            now=100)
        document, _ = muse_bridge.merge_chat(
            held, "Garden", [{"role": "user", "text": "bold please"}], now=200)
        self.assertEqual(document["messages"][0]["text"], "**bold** please")

    def test_a_longer_sidebar_chat_wins_and_a_human_title_survives(self):
        held, _ = muse_bridge.merge_chat(
            None, "Mine", [{"role": "user", "text": "Plan it"}], now=100)
        held["title_is_human"] = True
        held["archived"] = True
        document, changed = muse_bridge.merge_chat(
            held, "The site called it this",
            [{"role": "user", "text": "Plan it"},
             {"role": "assistant", "text": "From the phone"}], now=200)
        self.assertTrue(changed)
        self.assertEqual(document["title"], "Mine")
        self.assertTrue(document["archived"])
        self.assertEqual(len(document["messages"]), 2)

    def test_a_zero_import_says_what_the_page_looked_like(self):
        said = muse_bridge._diagnostic(
            {"composer": True, "hydration": "hydrated", "home_messages": 0,
             "chats_button": True, "rows": 0})
        self.assertIn("composer ready", said)
        self.assertIn("hydration hydrated", said)
        self.assertIn("Chats button pressed", said)
        self.assertIn("0 rows", said)

    def test_thread_names_are_stable_and_store_safe(self):
        self.assertEqual(
            muse_bridge.thread_chat_id(
                "https://muse.ai/thread/11111111-3333-4444"),
            "muse-11111111-3333-4444")
        self.assertEqual(muse_bridge.thread_chat_id("https://muse.ai/"),
                         "muse-main")

    def test_unfamiliar_thread_addresses_never_fold_into_one_chat(self):
        # The bug behind "23 chats found, 1 updated": anything the id
        # reader doesn't recognize used to become the main chat.
        shapes = [
            "https://muse.ai/thread/11111111-3333-4444",
            "https://muse.ai/chat/abcdef123456",
            "https://muse.ai/?thread=xyz789",
            "https://muse.ai/#/thread/qqq111",
            "https://muse.ai/workspace/7/conversation-9",
            "https://muse.ai/workspace/7/conversation-10",
            "https://muse.ai/",
        ]
        names = [muse_bridge.thread_chat_id(url) for url in shapes]
        self.assertEqual(len(set(names)), len(shapes), names)
        self.assertEqual(names[-1], "muse-main")
        for name in names:
            self.assertLessEqual(len(name), 128)
            self.assertRegex(name, r"^[A-Za-z0-9._-]+$")
        # Stable across runs, or every launch would duplicate the sidebar.
        self.assertEqual(names, [muse_bridge.thread_chat_id(u) for u in shapes])

    def test_the_pages_role_labels_arent_words_anybody_said(self):
        self.assertEqual(
            muse_bridge.clean_messages([
                {"role": "user", "text": "You:  Plan it"},
                {"role": "assistant", "text": "Assistant message: Done"},
                {"role": "system", "text": "hidden"},
                {"role": "assistant", "text": "  "}]),
            [{"role": "user", "text": "Plan it"},
             {"role": "assistant", "text": "Done"}])


def frame(payload, opcode=0x1, finished=True, mask=None):
    head = bytearray([(0x80 if finished else 0) | opcode])
    length = len(payload)
    bit = 0x80 if mask else 0
    if length < 126:
        head.append(bit | length)
    elif length < 65536:
        head.append(bit | 126)
        head += struct.pack("!H", length)
    else:
        head.append(bit | 127)
        head += struct.pack("!Q", length)
    if mask:
        head += mask
        payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    return bytes(head) + payload


class Framing(unittest.TestCase):
    def pair(self):
        mine, theirs = socket.socketpair()
        self.addCleanup(mine.close)
        self.addCleanup(theirs.close)
        ws = object.__new__(muse_bridge.WebSocket)
        ws.sock, ws.buffer = mine, b""
        return ws, theirs

    def test_fragmented_masked_and_large_messages_all_arrive_whole(self):
        ws, theirs = self.pair()
        theirs.sendall(frame(b'{"a"', finished=False)
                       + frame(b": 1}", opcode=0x0))
        self.assertEqual(ws.receive(), '{"a": 1}')
        theirs.sendall(frame(b"ping", opcode=0x9)
                       + frame(b"masked", mask=b"\x01\x02\x03\x04"))
        self.assertEqual(ws.receive(), "masked")
        big = "x" * 200000
        # A transcript read is genuinely this size, so the 64-bit length
        # isn't decoration.
        thread = threading.Thread(
            target=lambda: theirs.sendall(frame(big.encode())))
        thread.start()
        self.assertEqual(ws.receive(), big)
        thread.join()

    def test_outgoing_frames_are_masked_the_way_chrome_demands(self):
        ws, theirs = self.pair()
        ws.send('{"id": 1}')
        raw = theirs.recv(4096)
        self.assertEqual(raw[0], 0x81)
        self.assertTrue(raw[1] & 0x80)
        mask, payload = raw[2:6], raw[6:]
        self.assertEqual(bytes(b ^ mask[i % 4] for i, b in enumerate(payload)),
                         b'{"id": 1}')


class Server(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = muse_bridge.serve(config(HANABI_MUSE_BRIDGE_PORT="0",
                                              HANABI_MUSE_CDP_PORT="1"))
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.base = "http://127.0.0.1:%d" % cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def test_health_and_models_name_the_bridge(self):
        health = json.loads(urllib.request.urlopen(self.base + "/health").read())
        self.assertEqual(health["service"], muse_bridge.SERVICE)
        models = json.loads(urllib.request.urlopen(
            self.base + "/v1/models").read())
        self.assertEqual(models["data"][0]["id"], "muse-spark")

    def test_a_web_page_cant_spend_the_account(self):
        for path, data, headers, wanted in (
                ("/v1/models", None, {"Origin": "https://example.com"}, 403),
                ("/v1/chat/completions", b"{}",
                 {"Origin": "https://example.com",
                  "Content-Type": "application/json"}, 403),
                ("/v1/chat/completions", b"not json",
                 {"Content-Type": "text/plain"}, 415),
                ("/v1/chat/completions", b"not json",
                 {"Content-Type": "application/json"}, 400),
                ("/elsewhere", None, {}, 404)):
            request = urllib.request.Request(self.base + path, data=data,
                                             headers=headers)
            with self.assertRaises(urllib.error.HTTPError) as caught:
                urllib.request.urlopen(request, timeout=30)
            self.assertEqual(caught.exception.code, wanted, path)


class Launching(unittest.TestCase):
    def test_the_defaults_are_the_one_command_promise(self):
        held = config()
        self.assertEqual(held.site_url, "https://muse.ai/")
        self.assertEqual(held.base_url, "http://127.0.0.1:18610/v1")
        self.assertEqual(held.cdp_port, 9233)
        self.assertEqual(str(held.profile),
                         "/tmp/hanabi-muse-test-home/.config/hanabi/muse-profile")
        # The everyday Chrome profile is nowhere in any of this.
        self.assertNotIn("Google/Chrome", str(held.profile))

    def test_only_the_site_itself_is_the_site(self):
        held = config()
        self.assertTrue(held.same_site("https://muse.ai/thread/abc"))
        for other in ("https://muse.ai.example.com/thread/abc",
                      "http://muse.ai/", "https://example.com/", "", None):
            self.assertFalse(held.same_site(other), other)

    def test_a_recorded_pid_alone_isnt_proof_of_our_chrome(self):
        held = config(HANABI_MUSE_CONFIG_DIR="/tmp/hanabi-muse-test-cfg")
        held.config_dir.mkdir(parents=True, exist_ok=True)
        held.chrome_record.write_text(json.dumps(
            {"pid": 1, "port": 9233, "headless": True}))
        self.assertIsNone(run_muse.recorded_chrome(held))

    def test_a_named_chrome_wins(self):
        self.assertEqual(run_muse.find_chrome(
            config(HANABI_MUSE_CHROME="/somewhere/chrome")), "/somewhere/chrome")


if __name__ == "__main__":
    unittest.main(verbosity=2)
