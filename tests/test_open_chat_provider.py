"""The setup script wires a provider without taking somebody's row away."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "open_chat_provider.py"


class OpenChatProvider(unittest.TestCase):
    def run_script(self, settings, *args, **extra_env):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / ".settings.json"
            path.write_text(json.dumps(settings), encoding="utf-8")
            env = dict(os.environ, HANABI_SETTINGS_JSON=str(path))
            for name in ("MUSE_BASE_URL", "MUSE_MODEL", "MUSE_API_KEY"):
                env.pop(name, None)
            env.update(extra_env)
            done = subprocess.run(
                [sys.executable, str(SCRIPT), *args], cwd=tmp, env=env,
                capture_output=True, text=True)
            return done, json.loads(path.read_text(encoding="utf-8"))

    def test_a_fresh_row_points_at_this_mac_and_names_no_key(self):
        done, settings = self.run_script({}, MUSE_API_KEY="never-write-me")
        self.assertEqual(done.returncode, 0, done.stderr)
        row = settings["chat_providers"][0]
        self.assertEqual(row["base_url"], "http://127.0.0.1:8000/v1")
        self.assertEqual(row["model"], "muse-spark")
        self.assertEqual(row["api_key_env"], "MUSE_API_KEY")
        self.assertNotIn("api_key", row)
        self.assertNotIn("never-write-me", json.dumps(settings))
        self.assertNotIn("never-write-me", done.stdout + done.stderr)

    def test_the_environment_names_the_server_and_the_model(self):
        done, settings = self.run_script(
            {}, MUSE_BASE_URL="https://models.example.com/v1",
            MUSE_MODEL="big-one")
        self.assertEqual(done.returncode, 0, done.stderr)
        row = settings["chat_providers"][0]
        self.assertEqual(row["base_url"], "https://models.example.com/v1")
        self.assertEqual(row["model"], "big-one")
        self.assertNotIn("models.example.com", done.stdout)

    def test_an_existing_row_keeps_its_values_and_the_panels_stay(self):
        before = {
            "web_panels": [{"id": "notes", "name": "Notes",
                            "url": "https://notes.example.com/"}],
            "chat_providers": [{
                "id": "muse",
                "name": "Mine",
                "base_url": "http://127.0.0.1:9999/v1",
                "api_key": "local-only",
                "models": ["mine"],
            }],
        }
        done, settings = self.run_script(before)
        self.assertEqual(done.returncode, 0, done.stderr)
        row = settings["chat_providers"][0]
        self.assertEqual(row["name"], "Mine")
        self.assertEqual(row["base_url"], "http://127.0.0.1:9999/v1")
        self.assertEqual(row["kind"], "openai_compat")
        self.assertNotIn("api_key_env", row)
        self.assertNotIn("model", row)
        self.assertEqual(settings["web_panels"], before["web_panels"])

    def test_the_local_bridge_owns_the_address_and_the_reader_owns_the_rest(self):
        before = {
            "web_panels": [{"id": "notes", "name": "Notes",
                            "url": "https://notes.example.com/"}],
            "chat_providers": [{
                "id": "muse", "name": "Mine", "kind": "openai_compat",
                "base_url": "http://127.0.0.1:8000/v1",
                "api_key_env": "MUSE_API_KEY", "model": "muse-spark",
            }],
        }
        done, settings = self.run_script(
            before, "--local-bridge", "http://127.0.0.1:18610/v1")
        self.assertEqual(done.returncode, 0, done.stderr)
        row = settings["chat_providers"][0]
        # A stale address shouldn't turn a one-command launch into a chat
        # that can't answer, and the bridge needs to know which chat a
        # completion belongs to.
        self.assertEqual(row["base_url"], "http://127.0.0.1:18610/v1")
        self.assertTrue(row["send_chat_id"])
        self.assertEqual(row["name"], "Mine")
        self.assertEqual(settings["web_panels"], before["web_panels"])

    def test_a_fresh_bridge_row_needs_no_environment_at_all(self):
        done, settings = self.run_script(
            {}, "--local-bridge", "http://127.0.0.1:18610/v1")
        self.assertEqual(done.returncode, 0, done.stderr)
        row = settings["chat_providers"][0]
        self.assertEqual(row["base_url"], "http://127.0.0.1:18610/v1")
        self.assertTrue(row["send_chat_id"])
        self.assertNotIn("api_key", row)


if __name__ == "__main__":
    unittest.main()
