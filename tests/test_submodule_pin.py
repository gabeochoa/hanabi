"""The submodule pin check, against real git repositories built for the test.

A superproject with a gitlink and a nested vendor checkout is cheap to make
honestly -- `git update-index --cacheinfo 160000,...` writes the same index
entry `git submodule add` would -- so nothing here mocks git's answers.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/check_submodule_pin.py"
ENV = {
    **os.environ,
    "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
    "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
    "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null",
}


def git(cwd, *args):
    done = subprocess.run(["git", *args], cwd=cwd, env=ENV,
                          capture_output=True, text=True)
    if done.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)}: {done.stderr}")
    return done.stdout.strip()


class SubmodulePinTest(unittest.TestCase):
    # One pair of repositories for the class, copied per test: git init is
    # the slow part on a scanned filesystem, and no test needs its own
    # history beyond these two commits.
    @classmethod
    def setUpClass(cls):
        cls.template_tmp = tempfile.TemporaryDirectory()
        cls.template = Path(cls.template_tmp.name) / "hanabi"
        cls._build(cls.template)

    @classmethod
    def tearDownClass(cls):
        cls.template_tmp.cleanup()

    @classmethod
    def _build(cls, root):
        vendor = root / "vendor/afterhours"
        (vendor / "src").mkdir(parents=True)
        git(vendor, "init", "-q", "-b", "main")
        (vendor / "src/lib.h").write_text("// one\n")
        git(vendor, "add", ".")
        git(vendor, "commit", "-qm", "one")
        cls.old = git(vendor, "rev-parse", "HEAD")
        (vendor / "src/lib.h").write_text("// two\n")
        git(vendor, "commit", "-qam", "two")
        cls.pinned = git(vendor, "rev-parse", "HEAD")
        git(root, "init", "-q", "-b", "main")
        (root / "README.md").write_text("x\n")
        git(root, "add", "README.md")
        git(root, "update-index", "--add", "--cacheinfo",
            f"160000,{cls.pinned},vendor/afterhours")
        git(root, "commit", "-qm", "pin")

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / "hanabi"
        shutil.copytree(self.template, self.root)
        self.vendor = self.root / "vendor/afterhours"

    def tearDown(self):
        self.tmp.cleanup()

    def check(self, root=None, env=None):
        return subprocess.run(
            ["/usr/bin/python3", str(SCRIPT), str(root or self.root)],
            env={**ENV, **(env or {})}, capture_output=True, text=True)

    def test_pinned_checkout_builds_quietly(self):
        done = self.check()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stderr, "")

    def test_a_pull_without_the_submodule_update_stops_with_the_command(self):
        git(self.vendor, "checkout", "-q", self.old)
        done = self.check()
        self.assertEqual(done.returncode, 1)
        # One sentence naming both commits and the exact fix, then the
        # escape hatch on its own line.
        self.assertIn(self.old[:8], done.stderr)
        self.assertIn(self.pinned[:8], done.stderr)
        self.assertIn("git submodule update --init --recursive", done.stderr)
        self.assertIn("-Dallow-vendor-mismatch=true", done.stderr)

    def test_on_a_branch_at_the_pinned_commit_is_fine(self):
        git(self.vendor, "checkout", "-qb", "experiment")
        self.assertEqual(self.check().returncode, 0)

    def test_a_staged_pin_bump_is_the_new_pin(self):
        git(self.vendor, "checkout", "-q", self.old)
        git(self.root, "add", "vendor/afterhours")
        self.assertEqual(self.check().returncode, 0)

    def test_dirty_at_the_pin_warns_and_builds(self):
        (self.vendor / "src/lib.h").write_text("// proof patch\n")
        done = self.check()
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("local changes", done.stderr)

    def test_the_escape_hatch_builds_anything(self):
        git(self.vendor, "checkout", "-q", self.old)
        done = self.check(env={"HANABI_ALLOW_VENDOR_MISMATCH": "1"})
        self.assertEqual(done.returncode, 0, done.stderr)

    def test_an_uninitialised_submodule_names_the_same_command(self):
        shutil.rmtree(self.vendor)
        self.vendor.mkdir(parents=True)
        done = self.check()
        self.assertEqual(done.returncode, 1)
        self.assertIn("git submodule update --init --recursive", done.stderr)

    def test_a_tarball_with_the_vendor_tree_builds(self):
        export = Path(self.tmp.name) / "export"
        shutil.copytree(self.root, export,
                        ignore=shutil.ignore_patterns(".git"))
        self.assertEqual(self.check(export).returncode, 0)

    def test_a_tarball_without_the_vendor_tree_says_to_clone(self):
        export = Path(self.tmp.name) / "export"
        shutil.copytree(self.root, export,
                        ignore=shutil.ignore_patterns(".git"))
        shutil.rmtree(export / "vendor/afterhours/src")
        done = self.check(export)
        self.assertEqual(done.returncode, 1)
        self.assertIn("--recurse-submodules", done.stderr)
        self.assertNotIn("submodule update", done.stderr)

    def test_a_vendor_tree_that_is_not_a_checkout_builds(self):
        shutil.rmtree(self.vendor / ".git")
        self.assertEqual(self.check().returncode, 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
