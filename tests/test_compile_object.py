"""The depfile filter: the SDK goes, everything the project owns stays."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "compile_object", ROOT / "scripts/compile_object.py")
compile_object = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(compile_object)

CWD = "/Users/someone/hanabi"
ARGV = ["clang++", "-I/opt/homebrew/opt/openssl@3/include",
        "-isystem", f"{CWD}/vendor", "-I", "./.zig-cache/o/abc/branding",
        "-c", f"{CWD}/src/main.cpp", "-MD", "-MF", "main.d"]
DEPS = [
    f"{CWD}/src/main.cpp",
    f"{CWD}/src/ecs/../ui/design_buttons.h",
    # vendored, and it arrives through -isystem: -MMD would drop exactly
    # this one, which is why the filter exists instead
    f"{CWD}/vendor/afterhours/src/plugins/ui/component_config.h",
    f"{CWD}/src/api/../../vendor/nlohmann/json.hpp",
    ".zig-cache/o/abc/branding/branding.h",
    "/opt/homebrew/opt/openssl@3/include/openssl/ssl.h",
    "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform"
    "/Developer/SDKs/MacOSX.sdk/usr/include/c++/v1/vector",
    "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/include/stdio.h",
]


class DepfileTest(unittest.TestCase):
    def write(self, directory, deps, target="./.zig-cache/tmp/x/main.o"):
        path = Path(directory) / "main.d"
        body = " \\\n  ".join(compile_object.escape(d) for d in deps)
        path.write_text(f"{compile_object.escape(target)}: \\\n  {body}\n")
        return path

    def test_the_sdk_goes_and_the_project_stays(self):
        with tempfile.TemporaryDirectory() as d:
            path = self.write(d, DEPS)
            self.assertTrue(compile_object.filter_depfile(str(path), ARGV, CWD))
            kept = compile_object.tokens(path.read_text())
        self.assertEqual(kept[0], "./.zig-cache/tmp/x/main.o:")
        self.assertEqual(kept[1:], DEPS[:6])

    def test_a_repo_path_with_spaces_survives_the_round_trip(self):
        cwd = "/Users/some one/my hanabi"
        deps = [f"{cwd}/src/main.cpp", f"{cwd}/vendor/afterhours/src/ecs.h",
                "/Applications/Xcode.app/Contents/Developer/SDKs/MacOSX.sdk"
                "/usr/include/c++/v1/vector"]
        with tempfile.TemporaryDirectory() as d:
            path = self.write(d, deps)
            self.assertTrue(compile_object.filter_depfile(
                str(path), ["clang++", "-isystem", f"{cwd}/vendor"], cwd))
            kept = compile_object.tokens(path.read_text())
        self.assertEqual(kept[1:], deps[:2])

    def test_the_sdk_settings_file_coming_first_does_not_disable_the_filter(self):
        # What the real toolchain writes. Clang lists the SDK's
        # SDKSettings.json before the source, through -fdepfile-entry,
        # and the filter used to require its first entry to survive. It
        # never did, so every depfile kept the whole SDK and zig hashed
        # it after each compile. The fixture above put the source first,
        # which is why this passed while the build paid for it.
        deps = ["/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"
                "/SDKSettings.json", *DEPS]
        with tempfile.TemporaryDirectory() as d:
            path = self.write(d, deps)
            self.assertTrue(compile_object.filter_depfile(str(path), ARGV, CWD))
            kept = compile_object.tokens(path.read_text())
        self.assertEqual(kept[1:], DEPS[:6])

    def test_anything_unreadable_leaves_clangs_depfile_alone(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertFalse(compile_object.filter_depfile(
                str(Path(d) / "missing.d"), ARGV, CWD))
            junk = Path(d) / "junk.d"
            junk.write_text("not a depfile at all\n")
            self.assertFalse(compile_object.filter_depfile(str(junk), ARGV, CWD))
            self.assertEqual(junk.read_text(), "not a depfile at all\n")

    def test_a_source_outside_the_repo_is_not_filtered(self):
        # The comparison does not understand this tree, so it says nothing
        # rather than producing an object with no tracked dependencies.
        deps = ["/elsewhere/main.cpp", "/Applications/Xcode.app/x/vector"]
        with tempfile.TemporaryDirectory() as d:
            path = self.write(d, deps)
            before = path.read_text()
            self.assertFalse(compile_object.filter_depfile(str(path), ARGV, CWD))
            self.assertEqual(path.read_text(), before)

    def test_prelude_headers_leave_the_unit_depfile(self):
        with tempfile.TemporaryDirectory() as d:
            path = self.write(d, DEPS)
            prelude = Path(d) / "prelude.d"
            prelude.write_text(
                "prelude.h.gch: \\\n  " +
                " \\\n  ".join(compile_object.escape(x)
                                  for x in DEPS[1:4]) + "\n")
            self.assertTrue(compile_object.filter_depfile(
                str(path), ARGV, CWD, str(prelude)))
            kept = compile_object.tokens(path.read_text())
        self.assertEqual(kept[1:], [DEPS[0], *DEPS[4:6]])

    def test_an_unreadable_prelude_depfile_leaves_the_unit_alone(self):
        with tempfile.TemporaryDirectory() as d:
            path = self.write(d, DEPS)
            before = path.read_text()
            self.assertFalse(compile_object.filter_depfile(
                str(path), ARGV, CWD, str(Path(d) / "missing.d")))
            self.assertEqual(path.read_text(), before)

    def test_include_directories_in_both_spellings(self):
        dirs = compile_object.include_dirs(
            ["clang++", "-I/a", "-I", "/b", "-isystem", "/c", "-isystem/d",
             "-I", "rel", "-DHANABI_ENABLE_TLS"], CWD)
        self.assertEqual(dirs, ["/a", "/b", "/c", "/d", f"{CWD}/rel"])




class CacheTest(unittest.TestCase):
    """The shared cache: a hit has to be the compile, not an approximation."""

    def build(self, root, cache, out="x.o"):
        import os
        import subprocess
        env = {**os.environ, "HANABI_COMPILE_CACHE": str(cache),
               "HANABI_COMPILE_CACHE_STATS": "1"}
        return subprocess.run(
            ["python3", str(ROOT / "scripts/compile_object.py"), "clang++",
             "-std=c++23", "-O2", "-c", str(root / "src/x.cpp"),
             "-o", str(root / out), "-MD", "-MF", str(root / (out + ".d"))],
            cwd=root, env=env, capture_output=True, text=True)

    def tree(self, root, header="inline int v() { return 1; }\n"):
        (root / "src").mkdir(parents=True, exist_ok=True)
        (root / "src/v.h").write_text(header)
        (root / "src/x.cpp").write_text(
            '#include "v.h"\nconst char* f(){return __FILE__;}\nint g(){return v();}\n')

    def test_a_fresh_checkout_hits_and_a_header_edit_misses(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            a, b, cache = d / "a", d / "b", d / "cache"
            self.tree(a); self.tree(b)
            self.assertIn("miss", self.build(a, cache).stderr)
            hit = self.build(b, cache)
            self.assertIn("hit", hit.stderr, hit.stderr)
            self.assertEqual((a / "x.o").read_bytes(), (b / "x.o").read_bytes())
            # The checkout path is in neither object, which is why moving
            # one between them is safe at all.
            self.assertNotIn(str(a).encode(), (a / "x.o").read_bytes())
            self.tree(b, "inline int v() { return 2; }\n")
            self.assertIn("miss", self.build(b, cache, "y.o").stderr)
            # Flipping back finds the first object again, rather than
            # recompiling it the way a one-manifest cache does.
            self.tree(b)
            self.assertIn("hit", self.build(b, cache, "z.o").stderr)

    def test_a_new_header_and_the_kill_switch(self):
        import os
        import subprocess
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            self.tree(d / "a")
            self.build(d / "a", d / "cache")
            (d / "a/src/shadow.h").write_text("#pragma once\n")
            self.assertIn("miss", self.build(d / "a", d / "cache", "y.o").stderr)
            env = {**os.environ, "HANABI_COMPILE_CACHE": "0",
                   "HANABI_COMPILE_CACHE_STATS": "1"}
            done = subprocess.run(
                ["python3", str(ROOT / "scripts/compile_object.py"), "clang++",
                 "-c", str(d / "a/src/x.cpp"), "-o", str(d / "a/w.o"),
                 "-MD", "-MF", str(d / "a/w.d")],
                cwd=d / "a", env=env, capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stderr)

    def test_a_known_prelude_is_lazy_until_a_unit_needs_it(self):
        import os, subprocess
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); root, cache = d / "a", d / "cache"
            (root / "src").mkdir(parents=True)
            (root / "src/p.h").write_text("#pragma once\ninline int v(){return 7;}\n")
            (root / "src/x.cpp").write_text('#include "p.h"\nint g(){return v();}\n')
            env = {**os.environ, "HANABI_COMPILE_CACHE": str(cache)}
            def run(args):
                r = subprocess.run(["python3", str(ROOT/"scripts/compile_object.py"), *args],
                                   cwd=root, env=env, capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr); return r
            pch = ["clang++","-x","c++-header","-std=c++23","-O2","-c",str(root/"src/p.h"),
                   "-o",str(root/"p.gch"),"-MD","-MF",str(root/"p.d")]
            run(pch)
            unit = ["--pch-depfile",str(root/"p.d"),"clang++","-std=c++23","-O2",
                    "-include-pch",str(root/"p.gch"),"-c",str(root/"src/x.cpp"),
                    "-o",str(root/"x.o"),"-MD","-MF",str(root/"x.d")]
            run(unit)
            # Known inputs: the prelude step now writes only a placeholder,
            # and a unit that hits never turns it into a real PCH.
            run(pch)
            self.assertLess((root/"p.gch").stat().st_size, 4096)
            run(unit)
            self.assertLess((root/"p.gch").stat().st_size, 4096)
            # A novel unit builds the real prelude itself. Touching the
            # header first is the case a restored PCH got wrong.
            os.utime(root/"src/p.h")
            (root/"src/x.cpp").write_text('#include "p.h"\nint g(){return v()+1;}\n')
            run(unit)
            self.assertGreater((root/"p.gch").stat().st_size, 4096)


if __name__ == "__main__":
    unittest.main(verbosity=2)
