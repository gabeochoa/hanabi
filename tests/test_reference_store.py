#!/usr/bin/env python3
"""The reference store, over real HTTP on a loopback port it picks itself."""

import json
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "reference_store"))
import server as store  # noqa: E402


class ReferenceStore(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.http = store.serve("127.0.0.1", 0, str(Path(self.tmp.name) / "state.json"))
        threading.Thread(target=self.http.serve_forever, daemon=True).start()
        self.base = "http://127.0.0.1:%d" % self.http.server_address[1]

    def tearDown(self):
        self.http.shutdown()
        self.http.server_close()
        self.tmp.cleanup()

    def call(self, path, body=None, token="", method=None):
        request = urllib.request.Request(
            self.base + path,
            data=json.dumps(body).encode() if body is not None else None,
            method=method or ("PUT" if body is not None else "GET"),
            headers={"Content-Type": "application/json",
                     **({"Authorization": "Bearer " + token} if token else {})})
        try:
            with urllib.request.urlopen(request, timeout=5) as answer:
                return answer.status, answer.read().decode()
        except urllib.error.HTTPError as error:
            with error:
                return error.code, error.read().decode()

    def test_catalog_detail_and_plugin_files(self):
        status, body = self.call("/api/v1/store")
        self.assertEqual(status, 200)
        self.assertTrue(json.loads(body)["capabilities"]["install_sync"])
        _, body = self.call("/api/v1/plugins")
        catalog = json.loads(body)
        self.assertEqual([p["id"] for p in catalog["plugins"]],
                         ["thread-notes", "focus-clock"])
        self.assertNotIn("description", catalog["plugins"][0])
        _, body = self.call("/api/v1/plugins?query=timer")
        self.assertEqual([p["id"] for p in json.loads(body)["plugins"]], ["focus-clock"])
        _, body = self.call("/api/v1/plugins/thread-notes")
        self.assertIn("never sees your messages", json.loads(body)["description"])
        status, page = self.call("/plugins/thread-notes/")
        self.assertEqual(status, 200)
        self.assertIn("hanabi.storage", page)
        # A plugin path can't walk out of the plugins directory.
        self.assertEqual(self.call("/plugins/../catalog.json")[0], 404)
        self.assertEqual(self.call("/api/v1/plugins/nope")[0], 404)

    def test_install_sync_wins_by_time_and_separates_accounts(self):
        record = {"plugin_id": "thread-notes", "version": "1.0.0",
                  "placements": ["panel"], "consented_permissions": ["storage"],
                  "updated_at_ms": 100, "deleted": False}
        self.assertEqual(self.call("/api/v1/installs/thread-notes", record)[0], 200)
        older = {**record, "placements": ["sidebar"], "updated_at_ms": 50}
        _, body = self.call("/api/v1/installs/thread-notes", older)
        self.assertEqual(json.loads(body)["placements"], ["panel"])  # the winner stands
        _, body = self.call("/api/v1/installs")
        self.assertEqual(len(json.loads(body)["installs"]), 1)
        _, body = self.call("/api/v1/installs", token="somebody-else")
        self.assertEqual(json.loads(body)["installs"], [])
        bad = {**record, "consented_permissions": ["files.delete"], "updated_at_ms": 200}
        self.assertEqual(self.call("/api/v1/installs/thread-notes", bad)[0], 400)


if __name__ == "__main__":
    unittest.main(verbosity=1)
