"""The Gadget protocol's decisions, plus its published test vectors.

scripts/muse_gadget_proof.py runs the whole Noise-encrypted loop. This file
pins the pieces a proof could pass by luck: the Noise handshake bytes, the
pairing v5 vector, history shapes, merge rules, turn binding, and which
requests the loopback server will answer.
"""

import json
import os
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import muse_bridge  # noqa: E402
import muse_gadget_bridge as gadget  # noqa: E402

MAC = sys.platform == "darwin"


def config(**extra):
    env = {"HOME": "/tmp/hanabi-gadget-test-home"}
    env.update(extra)
    return muse_bridge.Config(env)


def event(name, seq=None, **payload):
    held = {"type": "event", "event": name, "payload": payload}
    if seq is not None:
        held["seq"] = seq
    return held


@unittest.skipUnless(MAC, "CryptoKit helper is macOS")
class Vectors(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.crypto = gadget.Crypto(config())

    @classmethod
    def tearDownClass(cls):
        cls.crypto.close()

    def test_noise_xx_matches_the_reference_handshake(self):
        noise = gadget.NoiseInitiator(
            self.crypto, ephemeral=bytes([1]) * 32, static=bytes([2]) * 32)
        self.assertEqual(
            noise.message1().hex(),
            "a4e09292b651c278b9772c569f5fa9bb13d906b46ab68c9df9dc2b4409f8a209")
        noise.receive_message2(bytes.fromhex(
            "5dfedd3b6bd47f6fa28ee15d969d5bb0ea53774d488bdaf9df1c6e0124b3ef"
            "22fad351e77ceb11c0a3c7a310c84044831d305ad1677bb5b736eff6f6392eee"
            "8cec9b87472408cc5453da0ec63e1efb527755c9beb48821d7649731ea1a8f0a"
            "9e77ca41f99841b62221002435d2fd5475"))
        message, send, receive = noise.finish()
        self.assertEqual(
            message.hex(),
            "6f7715b54f3863d7c6b58baab8f65a070327545ff9ce8db3e46a1e6447aaea"
            "6fd68349306605a3976f6c586e8090f39ac5aa1372fa48ce14de41b366cd331bee")
        self.assertEqual(
            send.encrypt(bytes.fromhex("636c69656e7420746f20736572766572")).hex(),
            "b3a96056e2eb0815f3709ea6214147a36504de812f862510f3bec715baeb87a6")
        self.assertEqual(
            receive.decrypt(bytes.fromhex(
                "185cbad4b42c803f7eaadd362b47d24e17c5df51b36fd55ddfb5f78d179e"
                "208d7540b496c2e79801")).hex(),
            "0a1608071a1208c8011a0b7b226f6b223a747275657d2001")

    def test_pairing_v5_matches_the_public_vector(self):
        identity = gadget.identity_from_mac("02:00:00:00:00:01", "homelink-000001")
        session = gadget.PairingSession(
            self.crypto, identity, version="1.0.0",
            private=(2).to_bytes(32, "big"),
            nonce=gadget._unb64url("EBESExQVFhcYGRobHB0eHw"))
        ready = session.hello({
            "action": "pairing_client_hello", "version": 5,
            "pairing_auth": "none", "pairing_policy": "confirm_app",
            "mobile_pub": "BGsX0fLhLEJH-Lzm5WOkQPJ3A32BLeszoPShOUXYmMKWT-NC4v4af5uO5-tKfA-eFivOM1drMV7Oy7ZAaDe_UfU",
            "mobile_nonce": "AAECAwQFBgcICQoLDA0ODw"})
        self.assertEqual(ready["device_pub"],
                         "BHzyexiNA09-ilI4AwS1GsPAiWnid_IbNaYLSPxHZpl4B3dVENuO0EApPZrGn3Qw27p9reY86YIpngS3nSJ4c9E")
        self.assertEqual(ready["transcript_hash"],
                         "18Rs196tzddPGuj18pZ8rWObWYpwoDUIwocjnUASj_0")
        self.assertEqual(ready["session_id"], "z0eNLGw5mczvD4a1F2ubSQ")
        finished = {"action": "pairing_encrypted",
                    "session_id": "z0eNLGw5mczvD4a1F2ubSQ", "counter": "0",
                    "ciphertext": "uwNX3KEkix5T6nWce3s2SKPPh-5E31x-UIHFSK6MpMUg562B",
                    "tag": "zT4kU6XK-rM7rvt3VEITLg"}
        session.confirm(session.decrypt(finished))
        with self.assertRaises(gadget.BridgeError):
            session.decrypt(finished)  # a replay clears the keys

    def test_the_whole_phone_flow_verifies_before_it_saves(self):
        identity = gadget.identity_from_mac("02:00:00:00:00:01", "homelink-000001")
        session = gadget.PairingSession(
            self.crypto, identity, version="1.0.0",
            private=(2).to_bytes(32, "big"),
            nonce=gadget._unb64url("EBESExQVFhcYGRobHB0eHw"))
        sent, order = [], []
        assembler = gadget.PacketAssembler()
        def send(packets):
            for packet in packets:
                raw = assembler.feed(packet)
                if raw and raw[:1] == b"{":
                    sent.append(json.loads(raw))
        controller = gadget.PairingController(
            session, "mgst_" + "A" * 43, send,
            lambda c: order.append("verified"),
            lambda c: order.append("saved"),
            lambda c: order.append("complete"))
        def deliver(value):
            for packet in gadget.encode_packets(json.dumps(value).encode()):
                controller.receive(packet)
        def seal(value, counter):
            key = bytes.fromhex(
                "ee25e7f1eb3c05cc8465634e5f634deed858862b1c4c35fa434dc926f7facaeb")
            raw = self.crypto.aes(
                True, key, gadget._pair_nonce(0, counter),
                json.dumps(value).encode(),
                ("hatch-link ble setup v1|z0eNLGw5mczvD4a1F2ubSQ|m2d|%d"
                 % counter).encode())
            return {"action": "pairing_encrypted",
                    "session_id": "z0eNLGw5mczvD4a1F2ubSQ",
                    "counter": str(counter),
                    "ciphertext": gadget._b64url(raw[:-16]),
                    "tag": gadget._b64url(raw[-16:])}
        deliver({"action": "get_device_info"})
        deliver({"action": "pairing_client_hello", "version": 5,
                 "pairing_auth": "none", "pairing_policy": "confirm_app",
                 "mobile_pub": "BGsX0fLhLEJH-Lzm5WOkQPJ3A32BLeszoPShOUXYmMKWT-NC4v4af5uO5-tKfA-eFivOM1drMV7Oy7ZAaDe_UfU",
                 "mobile_nonce": "AAECAwQFBgcICQoLDA0ODw"})
        deliver({"action": "pairing_encrypted",
                 "session_id": "z0eNLGw5mczvD4a1F2ubSQ", "counter": "0",
                 "ciphertext": "uwNX3KEkix5T6nWce3s2SKPPh-5E31x-UIHFSK6MpMUg562B",
                 "tag": "zT4kU6XK-rM7rvt3VEITLg"})
        deliver(seal({"action": "wifi_scan"}, 1))
        deliver(seal({"action": "provision_v2", "ssid": "ignored",
                      "password": "never-saved", "token_type": "device",
                      "access_token": "a", "refresh_token": "r"}, 2))
        self.assertEqual(order, ["verified", "saved", "complete"])
        self.assertEqual(sent[0]["node_id"], "homelink-000001")

    def test_a_new_pairing_offers_the_current_sdk_device_info(self):
        # Byte for byte in fields with the Linux SDK's SetupController: the
        # phone said "needs a firmware update" for our old homelink- id with
        # a name-only advertisement, while protocol 5 and version 0.1.0 were
        # already exactly what the current SDK sends.
        session = gadget.PairingSession(
            self.crypto, gadget.identity_from_mac("02:00:00:00:00:01"))
        sent = []
        assembler = gadget.PacketAssembler()
        controller = gadget.PairingController(
            session, "mgst_" + "A" * 43,
            lambda packets: [sent.append(json.loads(raw)) for raw in
                             (assembler.feed(p) for p in packets) if raw],
            lambda c: None, lambda c: None, lambda c: None)
        for packet in gadget.encode_packets(
                b'{"action":"get_device_info"}'):
            controller.receive(packet)
        self.assertEqual(sent, [{
            "type": "device_info", "node_id": "gadget-000001",
            "version": "0.1.0", "build_sha": "", "network_ready": True,
            "device_id": "hatch-link:02:00:00:00:00:01",
            "mac": "02:00:00:00:00:01", "model": "hatch_link",
            "pairing_protocol": 5, "pairing_auth": "none",
            "pairing_auth_epoch": 0, "pairing_policy": "confirm_app"}])

    def test_a_stored_pairing_keeps_the_id_its_tokens_were_issued_for(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            gadget.write_private(directory / "identity.json",
                                 {"mac": "02:00:00:00:00:01"})
            gadget.write_private(directory / "pairing.json", {
                "access_token": "a", "refresh_token": "r"})
            self.assertEqual(gadget.load_credentials(directory)["device_id"],
                             "homelink-000001")
            gadget.save_credentials(directory, {
                "access_token": "a", "refresh_token": "r",
                "device_id": "gadget-000001", "saved_at": 1})
            self.assertEqual(gadget.load_credentials(directory)["device_id"],
                             "gadget-000001")

    def test_the_bluetooth_helper_compiles_and_signs(self):
        held = gadget.build_pairing_helper(config())
        self.assertTrue(os.access(held, os.X_OK))
        self.assertTrue((held.parents[2] / "Contents" / "Info.plist").is_file())
        source = (ROOT / "scripts/muse_gadget/PairingHelper.swift").read_text()
        self.assertIn("CBAdvertisementDataServiceUUIDsKey", source)
        self.assertIn("withTimeInterval: 1.5", source)


class Framing(unittest.TestCase):
    def test_service_frames_name_the_daemon_and_the_gadget_api(self):
        daemon = gadget._fields(gadget.request_frame(7, "GET", "/chat/history"))
        self.assertNotIn(1, daemon)
        control = gadget._fields(gadget.request_frame(
            7, "POST", "/api/gadget/control", end=False, service=6))
        self.assertEqual(gadget._get_int(control, 1), 6)

    def test_chunks_reassemble_out_of_order_and_refuse_replays(self):
        chunks = gadget.frame_chunks(b"x" * 180000, ident=9)
        assembler = gadget.FrameAssembler()
        held = [assembler.decode(chunk) for chunk in reversed(chunks)]
        self.assertEqual(held[-1], b"x" * 180000)
        assembler = gadget.FrameAssembler()
        assembler.decode(chunks[0])
        with self.assertRaises(gadget.BridgeError):
            assembler.decode(chunks[0])

    def test_pairing_packets_stay_inside_a_ble_notification(self):
        packets = gadget.encode_packets(b"y" * 500)
        self.assertTrue(all(len(p) <= 20 for p in packets))
        assembler = gadget.PacketAssembler()
        self.assertEqual([assembler.feed(p) for p in packets][-1], b"y" * 500)

    def test_ndjson_survives_a_split_character(self):
        raw = json.dumps(event("delta.text_append", text="π")).encode() + b"\n"
        held = list(gadget.decode_events([raw[:30], raw[30:31], raw[31:]]))
        self.assertEqual(held[0]["payload"]["text"], "π")


class History(unittest.TestCase):
    def rows(self):
        return [gadget.history_row(row) for row in [
            {"seq": 1, "event_name": "message.user", "message_id": "u1",
             "role": "user", "display_text": "Plan it", "created_at": 1781000000},
            {"seq": 2, "event_name": "message.assistant",
             "message_id": "assistant-msg-a1",
             "payload": {"role": "assistant", "display_text": "Three pots",
                         "created_at_ms": 1781000060000,
                         "widgets": [
                             {"kind": "space_build_completed",
                              "data": json.dumps({"space_slug": "pots",
                                                  "display_name": "Pots"})},
                             {"kind": "space_build_completed",
                              "data": {"space_slug": "../etc"}},
                             {"kind": "space_build_completed",
                              "data": {"space_slug": "failed-one",
                                       "construction_status": "failed"}}]}},
            {"seq": 3, "event_name": "task.status", "payload": {}},
            {"seq": 4, "event_name": "message.assistant", "message_id": "draft",
             "display_text": "half", "display_text_ready": False}]]

    def test_flat_and_payload_rows_read_the_same_way(self):
        rows = [r for r in self.rows() if r]
        self.assertEqual([r["text"] for r in rows], ["Plan it", "Three pots"])
        self.assertEqual(rows[1]["created_at"], 1781000060)
        self.assertEqual(gadget.spaces_in(rows), {"pots": "Pots"})

    def test_a_web_import_adopts_ids_instead_of_duplicating(self):
        held, _ = muse_bridge.merge_chat(None, "Main chat", [
            {"role": "user", "text": "Plan it"},
            {"role": "assistant", "text": "Three pots"},
            {"role": "user", "text": "Still unsent"}], now=300)
        document, changed = gadget.merge_main(
            held, [r for r in self.rows() if r], now=400)
        self.assertTrue(changed)
        self.assertEqual(len(document["messages"]), 3)
        self.assertEqual(document["messages"][1]["local_id"],
                         "muse-gadget:assistant-msg-a1")
        self.assertEqual(document["messages"][2]["text"], "Still unsent")
        _, again = gadget.merge_main(document, [r for r in self.rows() if r],
                                     now=500)
        self.assertFalse(again)

    def test_an_incremental_page_appends(self):
        document, _ = gadget.merge_main(None, [r for r in self.rows() if r],
                                        now=400)
        document, _ = gadget.merge_main(document, [{
            "role": "user", "text": "From the phone", "message_id": "u2",
            "seq": 9, "created_at": 1781000900, "widgets": []}], now=1781000900)
        self.assertEqual(document["messages"][-1]["text"], "From the phone")


    def test_web_import_times_cant_park_old_words_after_the_tip(self):
        # Gabe's live bug: every web row carried import time, so old rows
        # sorted after the newest fetched window.
        held, _ = muse_bridge.merge_chat(None, "Main chat", [
            {"role": "user", "text": "Plan it"},
            {"role": "assistant", "text": "an old copy Muse has since corrected"}],
            now=1781100000)
        rows = [r for r in self.rows() if r] + [{
            "role": "assistant", "text": "The tip", "message_id": "tip",
            "seq": 9, "created_at": 1781009000, "widgets": []}]
        document, _ = gadget.merge_main(held, rows, now=1781100000)
        self.assertEqual(document["messages"][-1]["text"], "The tip")
        self.assertEqual(document["updated_at"], 1781009000)
        self.assertEqual(len(document["messages"]), 4)  # nothing deleted

    def test_a_side_chat_never_takes_the_main_chats_rows(self):
        client = gadget.Client(config(HANABI_MUSE_CONFIG_DIR="/tmp/x-fresh"),
                               crypto=object())
        client.main_ids = {"u1"}
        client.fetch_history = lambda session=None, after=None: ([{
            "role": "user", "text": "Plan it", "message_id": "u1", "seq": 1,
            "created_at": 1781000000, "widgets": []}], 1)
        with self.assertRaises(gadget.BridgeError):
            client.sync_chat("muse-x", "11111111-3333-4444-5555-666666666666")


class Turns(unittest.TestCase):
    def test_only_the_answer_to_this_message_counts(self):
        turn = gadget.Turn()
        turn.take(event("message.user", 1, message_id="other"))
        turn.take(event("delta.text_append", 10, message_id="theirs",
                        text="not yours"))
        turn.acknowledge({"message_id": "mine"})
        turn.take(event("message.user", 2, message_id="mine"))
        turn.take(event("delta.text_append", 11, message_id="r1", text="Four"))
        turn.take(event("delta.message_done", 12, message_id="r1",
                        display_text="Four."))
        turn.take(event("message.user", 3, message_id="later"))
        turn.take(event("delta.text_append", 13, message_id="r2",
                        text=" later stuff"))
        turn.take(event("task.status", 14, status="completed",
                        reply_to_message_id="mine", task_id="t"))
        self.assertEqual(turn.text(), "Four.")
        self.assertTrue(turn.complete())

    def test_a_foreign_parent_wins_over_timing(self):
        turn = gadget.Turn()
        turn.acknowledge({"message_id": "mine"}, fresh=True)
        turn.take(event("delta.message_done", message_id="r",
                        reply_to_message_id="somebody-else",
                        display_text="No"))
        self.assertEqual(turn.text(), "")

    def test_counted_local_chats_get_private_random_sessions(self):
        with tempfile.TemporaryDirectory() as tmp:
            held = config(HANABI_MUSE_CONFIG_DIR=tmp)
            client = gadget.Client(held, crypto=object())
            first = client.session_for("c1")
            self.assertNotEqual(first, "c1")
            self.assertEqual(gadget.Client(held, crypto=object()).session_for("c1"),
                             first)
            self.assertIsNone(client.session_for("muse-main"))


class AccountAndServer(unittest.TestCase):
    def test_saved_servers_outside_the_sdk_list_are_never_dialled(self):
        held = {"access_token": "a", "refresh_token": "r",
                "device_id": "homelink-1", "api_url": "https://evil.example",
                "noise_host": "evil.example"}
        account = gadget.Account(config(), held)
        self.assertEqual(account.root, "https://api.muse.ai")
        self.assertEqual(account.noise_host, "hatch.metaaivm.com")

    def test_sdk_tokens_are_checked_without_being_echoed(self):
        with self.assertRaises(gadget.BridgeError) as caught:
            gadget.validate_sdk_token("secret-ish")
        self.assertNotIn("secret-ish", str(caught.exception))
        self.assertTrue(gadget.validate_sdk_token("mgst_" + "A" * 43))

    def test_spaces_load_their_own_files_but_cant_chat(self):
        held = config(HANABI_MUSE_BRIDGE_PORT="0")
        client = gadget.Client(held, crypto=object())
        client.state["spaces"] = {"pots": "Pots"}
        client.space_file = lambda slug, path: b"<h1>Pots</h1>"
        server = gadget.serve(held, client)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base = "http://127.0.0.1:%d" % held.port
        try:
            request = urllib.request.Request(
                base + "/spaces/pots/index.html", headers={"Origin": base})
            self.assertIn(b"Pots", urllib.request.urlopen(request).read())
            for url, origin in [(base + "/spaces/pots/index.html",
                                 "https://example.com"),
                                (base + "/v1/models", base)]:
                with self.assertRaises(urllib.error.HTTPError) as caught:
                    urllib.request.urlopen(urllib.request.Request(
                        url, headers={"Origin": origin}))
                self.assertEqual(caught.exception.code, 403)
        finally:
            server.shutdown()


class Launch(unittest.TestCase):
    def test_the_bridge_answers_while_the_import_is_still_running(self):
        # `make muse` waits for /health, so health arriving only after the
        # import would put Muse's wake-up and every history page back in
        # front of the window.
        held = config(HANABI_MUSE_BRIDGE_PORT="0")
        client = gadget.Client(held, crypto=object())
        release = threading.Event()
        client.connect = lambda force=False: None
        client.sync = lambda say=lambda text: None, full=True: (
            release.wait(10), (0, False))[1]
        server = gadget.serve(held, client)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base = "http://127.0.0.1:%d" % held.port
        try:
            self.assertTrue(client.import_in_background())
            self.assertFalse(client.import_in_background())  # one at a time
            health = json.loads(urllib.request.urlopen(
                base + "/health", timeout=5).read())
            self.assertTrue(health["ok"] and health["importing"])
            # A relaunch asking a running bridge to refresh gets an answer
            # when the import starts, not when it finishes.
            answer = urllib.request.urlopen(urllib.request.Request(
                base + "/refresh", data=b"", method="POST"), timeout=5)
            self.assertEqual(answer.status, 202)
            self.assertFalse(json.loads(answer.read())["started"])
        finally:
            release.set()
            server.shutdown()


class Widgets(unittest.TestCase):
    def test_every_card_survives_the_import_and_the_marker_doesnt(self):
        row = gadget.history_row({
            "event_name": "message.assistant", "message_id": "m1",
            "role": "assistant", "payload": {
                "display_text": "Poke it:\n\n[[hatch_widget:demo]]",
                "widgets": [
                    {"widget_id": "demo", "kind": "custom_html",
                     "data": {"html": "<button>+</button>"},
                     "state": {"version": 1, "data": {"count": 1}}},
                    {"widget_id": "q", "kind": "option",
                     "data": {"options": ["Yes", "No"]}},
                    {"widget_id": "x", "kind": "quantum_cart_v9",
                     "data": {"total": "$42"}}]}})
        self.assertEqual(row["text"], "Poke it:")
        self.assertEqual([w["widget_id"] for w in row["widgets"]],
                         ["demo", "q", "x"])
        document, changed = gadget.merge_rows(None, [row])
        self.assertTrue(changed)
        self.assertEqual(len(document["messages"][0]["widgets"]), 3)
        # A later page that doesn't mention cards isn't saying they left.
        quiet = dict(row, widgets=[], text="Poke it, again:")
        document, _ = gadget.merge_rows(document, [quiet])
        self.assertEqual(len(document["messages"][0]["widgets"]), 3)

    def test_a_card_with_no_words_is_still_a_message(self):
        row = gadget.history_row({
            "event_name": "message.assistant", "message_id": "m2",
            "role": "assistant", "payload": {
                "display_text": "[[hatch_widget:only]]",
                "widgets": [{"widget_id": "only", "kind": "option",
                             "data": {"options": ["Red"]}}]}})
        self.assertIsNotNone(row)
        self.assertEqual(row["text"], "")

    def test_html_over_a_megabyte_loses_its_markup_and_keeps_its_card(self):
        held = gadget.sanitize_widgets([{
            "widget_id": "big", "kind": "html",
            "data": {"html": "<p>" + "x" * (gadget.WIDGET_HTML_CAP + 5)}}])
        self.assertEqual(held[0]["data"]["html"], "")
        self.assertTrue(held[0]["data"]["html_too_big"])
        self.assertIn("1 MB", held[0]["fallback_text"])

    def test_unknown_shapes_log_names_and_types_never_values(self):
        with tempfile.TemporaryDirectory() as tmp:
            held = config(HANABI_MUSE_CONFIG_DIR=tmp)
            widget = {"widget_id": "w", "kind": "briefing_v9", "data": {
                "title": "The week ahead", "jane.doe@example.com <Jane>": 1,
                "items": [{"label": "Dentist", "when": "2:30"}]}}
            gadget.note_widget_shapes(held, [widget])
            gadget.note_widget_shapes(held, [widget])  # once, not per import
            log = Path(tmp, "muse-widget-shapes.log").read_text()
            self.assertEqual(len(log.strip().splitlines()), 1)
            self.assertIn("briefing_v9", log)
            self.assertIn('"label": "string"', log)
            for private in ("Dentist", "The week ahead", "@", "<Jane>"):
                self.assertNotIn(private, log)
            # A kind Hanabi draws properly isn't homework.
            gadget.note_widget_shapes(held, [
                {"widget_id": "o", "kind": "option", "data": {"options": []}},
                {"widget_id": "h", "kind": "mystery", "data": {"html": "<p>x"}}])
            self.assertEqual(len(Path(tmp, "muse-widget-shapes.log")
                                 .read_text().strip().splitlines()), 1)

    def test_the_state_endpoint_keeps_state_and_says_when_it_couldnt_sync(self):
        with tempfile.TemporaryDirectory() as tmp:
            held = config(HANABI_MUSE_CONFIG_DIR=tmp,
                          HANABI_MUSE_BRIDGE_PORT="0")
            client = gadget.Client(held, crypto=object())
            # Muse's machine refuses gadget state saves with a 403 today;
            # that has to read as "kept here", never as a failed save.
            client.connection = object()
            client.push_widget_state = lambda *a: (False, 403)
            server = gadget.serve(held, client)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            base = "http://127.0.0.1:%d" % held.port
            key = gadget.widget_state_key("cp4_muse_c1", "demo")
            try:
                request = urllib.request.Request(
                    base + "/widgets/demo/state",
                    data=json.dumps({"state": {"count": 2}, "key": key,
                                     "base_version": 1}).encode(),
                    headers={"Content-Type": "application/json"},
                    method="PUT")
                answer = json.loads(urllib.request.urlopen(request).read())
                self.assertTrue(answer["ok"])
                self.assertFalse(answer["synced"])
                self.assertEqual(answer["upstream_status"], 403)
                got = json.loads(urllib.request.urlopen(
                    base + "/widgets/demo/state?key=" + key).read())
                self.assertEqual(got["state"], {"count": 2})
                # A web page still can't talk to this bridge at all.
                with self.assertRaises(urllib.error.HTTPError) as caught:
                    urllib.request.urlopen(urllib.request.Request(
                        base + "/widgets/demo/state",
                        headers={"Origin": "https://example.com"}))
                self.assertEqual(caught.exception.code, 403)
            finally:
                server.shutdown()


if __name__ == "__main__":
    unittest.main(verbosity=2)
