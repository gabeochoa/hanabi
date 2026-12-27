import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class MakeStep(unittest.TestCase):
    def fake_zig(self, tmp):
        path = Path(tmp) / "zig"
        path.write_text(
            "#!/bin/sh\n"
            "if [ \"$2\" = --help ]; then\n"
            "  printf 'Steps:\\n  install (default)  x\\n  run  x\\n  run-mock  x\\n"
            "  run-dev  x\\n  live  x\\n  butterfly  x\\n  test  x\\n  gate  x\\n  core  x\\n"
            "  client  x\\n  ui  x\\n  test-core  x\\n  test-client  x\\n"
            "  test-ui  x\\n\\nGeneral Options:\\n'\n"
            "else\n"
            "  printf 'ran:%s\\n' \"$*\"\n"
            "fi\n",
            encoding="utf-8",
        )
        path.chmod(0o755)
        return path

    def run_step(self, *args):
        with tempfile.TemporaryDirectory() as tmp:
            zig = self.fake_zig(tmp)
            return subprocess.run(
                [sys.executable, str(ROOT / "scripts/make_step.py"), str(zig), *args],
                capture_output=True, text=True,
            )

    def test_known_target_forwards_flags(self):
        done = self.run_step("test", "-Dopt=0")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("ran:build test -Dopt=0", done.stdout)

    def test_a_launch_target_doesnt_read_the_step_list(self):
        # The fake's --help would answer, so the evidence is the command it
        # ran: a launch goes straight to the build.
        done = self.run_step("run")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("ran:build run", done.stdout)

    def test_unknown_target_explains_launch_targets(self):
        done = self.run_step("launch-it")
        self.assertEqual(done.returncode, 2)
        self.assertIn("there's no target named 'launch-it'", done.stderr)
        self.assertIn("make live", done.stderr)
        self.assertIn("make run", done.stderr)
        self.assertIn("make run-mock", done.stderr)
        self.assertNotIn("ran:", done.stdout)

    def test_check_requires_the_forwarded_launch_and_gate_steps(self):
        done = self.run_step("--check")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("all 14 forwarded names are real", done.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
