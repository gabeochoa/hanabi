"""The e2e source closure can go red, in both directions."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "check_e2e_sources", ROOT / "scripts/check_e2e_sources.py")
checker = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checker)

BUILD = '''
const core_sources = [_][]const u8{};
const client_sources = [_][]const u8{};
const client_arc_sources = [_][]const u8{};
const ui_sources = [_][]const u8{ "src/a.cpp", "src/b.cpp" };
const ui_objc_sources = [_][]const u8{};
const ui_arc_sources = [_][]const u8{};
const app_sources = [_][]const u8{};
const app_stamp_source = [_][]const u8{};
const e2e_sources = [_][]const u8{ E2E };
const library_prelude_sources = [_][]const u8{};
const http_prelude_sources = [_][]const u8{};
const api_prelude_sources = [_][]const u8{ API_PRELUDE };
'''


class E2eSourcesTest(unittest.TestCase):
    def tree(self, directory, e2e='"src/a.cpp"', api_prelude=''):
        root = Path(directory)
        (root / "src").mkdir()
        (root / "vendor/afterhours/src").mkdir(parents=True)
        (root / "build.zig").write_text(BUILD.replace("E2E", e2e).replace("API_PRELUDE", api_prelude))
        (root / "src/build_config.h").write_text("#pragma once\n")
        # a reaches the macro two headers down; b never does
        (root / "src/a.cpp").write_text('#include "mid.h"\n')
        (root / "src/mid.h").write_text("#include <afterhours/src/lib.h>\n")
        (root / "vendor/afterhours/src/lib.h").write_text(
            "#pragma once\n#ifdef AFTER_HOURS_ENABLE_E2E_TESTING\n#endif\n")
        (root / "src/b.cpp").write_text("#include <vector>\nint b;\n")
        return root

    def test_the_honest_list_passes(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(checker.check(self.tree(d)), [])

    def test_a_missing_source_is_the_dangerous_direction(self):
        with tempfile.TemporaryDirectory() as d:
            problems = checker.check(self.tree(d, e2e=""))
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("lose its test hooks", problems[0])

    def test_a_new_include_moves_a_source_onto_the_list(self):
        with tempfile.TemporaryDirectory() as d:
            root = self.tree(d)
            (root / "src/b.cpp").write_text('#include "mid.h"\n')
            problems = checker.check(root)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("src/b.cpp", problems[0])

    def test_a_stale_entry_is_reported_too(self):
        with tempfile.TemporaryDirectory() as d:
            problems = checker.check(
                self.tree(d, e2e='"src/a.cpp", "src/b.cpp"'))
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("any more", problems[0])

    def test_a_prelude_can_move_a_source_onto_the_list(self):
        # b.cpp spells no include that reaches the macro. Its prelude does,
        # and clang gets that as -include-pch, so the source's own closure
        # looks innocent while its translation isn't.
        with tempfile.TemporaryDirectory() as d:
            root = self.tree(d, api_prelude='"src/b.cpp"')
            (root / "src/api").mkdir()
            (root / "src/api/api_prelude.h").write_text('#include "../mid.h"\n')
            problems = checker.check(root)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("src/b.cpp", problems[0])

    def test_an_unreadable_include_fails_rather_than_shrugging(self):
        with tempfile.TemporaryDirectory() as d:
            root = self.tree(d)
            (root / "src/mid.h").write_text("#include SOME_MACRO\n")
            problems = checker.check(root)
        self.assertTrue(any("cannot read" in p for p in problems), problems)


if __name__ == "__main__":
    unittest.main(verbosity=2)
