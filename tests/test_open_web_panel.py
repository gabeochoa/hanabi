"""The setup script gains links without taking somebody's row away."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "open_web_panel.py"
LINKS = [
    "--link", "home", "Home", "/",
    "--link", "spaces", "Spaces", "/spaces",
]


class OpenWebPanel(unittest.TestCase):
    def run_script(self, settings, *extra):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / ".settings.json"
            path.write_text(json.dumps(settings), encoding="utf-8")
            env = dict(os.environ, HANABI_SETTINGS_JSON=str(path))
            done = subprocess.run(
                [sys.executable, str(SCRIPT), "--id", "notes", "--name",
                 "Notes", "--url", "https://notes.example.com/",
                 *LINKS, *extra],
                cwd=tmp, env=env, capture_output=True, text=True)
            return done, json.loads(path.read_text(encoding="utf-8"))

    def test_a_fresh_row_carries_its_links(self):
        done, settings = self.run_script({})
        self.assertEqual(done.returncode, 0, done.stderr)
        row = settings["web_panels"][0]
        self.assertEqual([link["id"] for link in row["links"]],
                         ["home", "spaces"])
        self.assertEqual(row["links"][1]["path"], "/spaces")

    def test_an_existing_row_gains_only_the_links_it_lacks(self):
        before = {
            "token": "keep",
            "web_panels": [{
                "id": "notes",
                "name": "Mine",
                "url": "https://notes.example.com/deep/keep?x=1",
                "placement": "panel",
                "width": 640,
                "links": [{"id": "home", "name": "Start", "path": "/start"}],
            }],
        }
        done, settings = self.run_script(before)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertNotIn("notes.example.com", done.stdout)
        row = settings["web_panels"][0]
        self.assertEqual(row["url"], before["web_panels"][0]["url"])
        self.assertEqual(row["name"], "Mine")
        self.assertEqual(row["width"], 640)
        self.assertEqual(row["links"][0],
                         {"id": "home", "name": "Start", "path": "/start"})
        self.assertEqual([link["id"] for link in row["links"]],
                         ["home", "spaces"])
        self.assertEqual(settings["token"], "keep")

    def test_a_row_from_before_links_gets_them_all(self):
        done, settings = self.run_script({"web_panels": [{
            "id": "notes", "name": "Notes",
            "url": "https://notes.example.com/kept",
            "placement": "panel", "width": 920,
        }]})
        self.assertEqual(done.returncode, 0, done.stderr)
        row = settings["web_panels"][0]
        self.assertEqual(row["url"], "https://notes.example.com/kept")
        self.assertEqual([link["id"] for link in row["links"]],
                         ["home", "spaces"])


if __name__ == "__main__":
    unittest.main()
