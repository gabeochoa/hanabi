"""The draft generator, against a real little repository.

The claims that matter aren't the heuristics -- a reviewer can swap any
highlight -- they're the gates around them: a draft says draft, the tool
refuses to write where the app reads published notes, there's no verb that
publishes, and the manifest checker rejects a draft somebody copied in.
"""
import importlib.util
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "release_notes", ROOT / "scripts/release_notes.py")
rn = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(rn)

ENV = {
    **os.environ,
    "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null",
    "GIT_AUTHOR_NAME": "Ada Example", "GIT_AUTHOR_EMAIL": "ada@example.invalid",
    "GIT_COMMITTER_NAME": "Ada Example",
    "GIT_COMMITTER_EMAIL": "ada@example.invalid",
}


def git(repo, *args, **extra):
    done = subprocess.run(
        ["git", "-c", "commit.gpgsign=false", "-c", "init.defaultBranch=main",
         *args], cwd=repo, env={**ENV, **extra}, capture_output=True, text=True)
    if done.returncode:
        raise AssertionError(done.stderr)
    return done.stdout.strip()


def commit(repo, path, body, subject, **extra):
    target = repo / path
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(body)
    git(repo, "add", path)
    git(repo, "commit", "-q", "-m", subject, **extra)
    return git(repo, "rev-parse", "HEAD")


class ReleaseNotesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.repo = Path(self.tmp.name) / "repo"
        self.repo.mkdir()
        git(self.repo, "init", "-q")
        git(self.repo, "remote", "add", "origin",
            "https://github.com/example/hanabi.git")
        self.base = commit(self.repo, "src/app.h", "// base\n", "Base")

    def tearDown(self):
        self.tmp.cleanup()

    def build_history(self):
        # A merged feature with a Labs switch, a fix, upkeep, and an
        # author string that names a process.
        git(self.repo, "switch", "-q", "-c", "send-chords")
        commit(self.repo, "src/ui/experiments.h",
               'inline constexpr int x = Availability::Live;\n' * 3,
               "Let a chord send now")
        commit(self.repo, "tests/test_chords.cpp", "// proof\n",
               "test(ui): drive the chord")
        git(self.repo, "switch", "-q", "main")
        git(self.repo, "merge", "-q", "--no-ff", "send-chords", "-m",
            "Merge pull request #9 from example/send-chords")
        commit(self.repo, "src/app.h", "// fixed\n",
               "Stop the composer losing drafts")
        commit(self.repo, "src/other.h", "// other\n", "Draw calmer rows",
               GIT_AUTHOR_NAME="lane_deadbeef42",
               GIT_AUTHOR_EMAIL="lane@example.invalid")
        commit(self.repo, "docs/notes.md", "docs\n", "Document the rows")
        return git(self.repo, "rev-parse", "HEAD")

    def test_draft_from_commits_and_pull_requests(self):
        head = self.build_history()
        draft = rn.make_draft(self.base, head, "0.3.0", root=self.repo)
        self.assertEqual(draft["status"], "draft")
        texts = [h["text"] for h in draft["highlights"]]
        self.assertIn("Let a chord send now", texts)
        self.assertIn("Draw calmer rows", texts)
        chord = next(h for h in draft["highlights"]
                     if h["text"] == "Let a chord send now")
        self.assertTrue(chord["beta"])            # the Labs switch went live
        self.assertEqual(chord["pull_request"], 9)
        self.assertEqual(draft["fixes"], 1)
        self.assertEqual(draft["contributors"], ["Ada Example"])
        self.assertEqual(draft["review"]["authors_not_credited"], 1)
        self.assertEqual(draft["source"]["pull_requests"], [9])
        self.assertTrue(draft["source"]["compare_url"].startswith(
            "https://github.com/example/hanabi/compare/"))
        self.assertIn("(beta)", rn.preview(draft))
        # No email anywhere in a draft people paste around.
        self.assertNotIn("example.invalid", json.dumps(draft))

    def test_nothing_publishes(self):
        head = self.build_history()
        # Writing where the app reads published notes is refused outright.
        args = type("A", (), {"output": str(ROOT / "resources" / "x.json"),
                              "force": False, "frm": self.base, "to": head,
                              "version": "0.3.0", "date": None})()
        with self.assertRaises(rn.ReleaseNotesError):
            rn.cmd_draft(args)
        # A draft copied into a manifest fails the checker by name.
        draft = rn.make_draft(self.base, head, "0.3.0", root=self.repo)
        manifest = Path(self.tmp.name) / "release-notes.json"
        manifest.write_text(json.dumps({"format": 1, "releases": [draft]}))
        errors = rn.check_manifest(manifest)
        self.assertTrue(any("draft" in e for e in errors), errors)
        self.assertTrue(any("review block" in e for e in errors), errors)
        # And the tool simply has no publishing verb to reach for.
        source = (ROOT / "scripts/release_notes.py").read_text()
        self.assertNotIn('add_parser("publish"', source)
        self.assertNotIn('add_parser("accept"', source)

    def test_shipped_manifest_is_readable(self):
        self.assertEqual(rn.check_manifest(), [])

    def test_versions_are_strict(self):
        for bad in ("0.3", "v0.3.0", "0.3.0-beta", ""):
            with self.assertRaises(rn.ReleaseNotesError):
                rn.version_key(bad)


if __name__ == "__main__":
    unittest.main(verbosity=1)
