#!/usr/bin/env python3
"""Build with AddressSanitizer + UndefinedBehaviorSanitizer, on a toolchain
whose sanitizer runtime actually runs on this Mac.

    scripts/build_sanitized.py                 # the app and the harness
    scripts/build_sanitized.py uitest-build
    scripts/build_sanitized.py test_agentcloud -Dtls=false

`-Dsanitize=true` is the build option (build.zig); this script exists
because the active Xcode is not always a toolchain you can use it with.
Measured on the machine the option was written on: the selected Xcode's
clang 17 links against a Command Line Tools SDK whose .tbd files name
architectures its linker has never heard of, and with SDKROOT pointed at
its own SDK it builds a binary whose ASan runtime spins at 100% CPU
before main, on a program consisting of `int main() {}`. Newer Xcodes
sitting beside it work fine. Nothing in the version numbers says that
reliably, so the script probes: each candidate compiles and RUNS a tiny
sanitized program that faults on purpose, and the first one that reports
the fault promptly is the toolchain. Set DEVELOPER_DIR yourself to skip
the search and take the probe's word for that one only.
"""

import glob
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROBE = """
#include <cstdlib>
int main(int argc, char**) {
    if (argc > 1) { char* p = new char[8]; delete[] p; return p[0]; }
    return 0;
}
"""


def candidates():
    if os.environ.get("DEVELOPER_DIR"):
        return [Path(os.environ["DEVELOPER_DIR"])]
    found = []
    for pattern in ("/Applications/Xcode*.app", str(Path.home() / "Applications/Xcode*.app")):
        found.extend(Path(p) / "Contents/Developer" for p in glob.glob(pattern))
    # Newest-looking first; the probe decides, this only saves time. The
    # Command Line Tools go last rather than not at all: a Mac with no
    # Xcode at all can still have a working runtime in there, and this
    # script used to tell that Mac to install one it didn't need.
    return sorted(found, reverse=True) + [Path("/Library/Developer/CommandLineTools")]


def probe(developer):
    sdk = developer / "Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
    if not sdk.exists():
        sdk = developer / "SDKs/MacOSX.sdk"
    if not sdk.exists():
        return None, "no macOS SDK"
    env = {**os.environ, "DEVELOPER_DIR": str(developer), "SDKROOT": str(sdk)}
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "probe.cpp"
        src.write_text(PROBE)
        exe = Path(tmp) / "probe"
        built = subprocess.run(
            ["clang++", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             "-g", str(src), "-o", str(exe)],
            env=env, capture_output=True, text=True, timeout=120)
        if built.returncode != 0:
            return None, (built.stderr.strip().splitlines() or ["compile failed"])[-1]
        for argv, want in (([str(exe)], None), ([str(exe), "fault"], "AddressSanitizer")):
            try:
                ran = subprocess.run(argv, env={**env, "ASAN_OPTIONS": "symbolize=0"},
                                     capture_output=True, text=True, timeout=15)
            except subprocess.TimeoutExpired:
                return None, "its ASan runtime never reaches main"
            if want is None and ran.returncode != 0:
                return None, f"a clean sanitized program exited {ran.returncode}"
            if want and want not in (ran.stdout + ran.stderr):
                return None, "it did not report a deliberate use-after-free"
    version = subprocess.run(["clang++", "--version"], env=env,
                             capture_output=True, text=True)
    return env, version.stdout.splitlines()[0] if version.stdout else "clang++"


def main():
    chosen = None
    for developer in candidates():
        env, why = probe(developer)
        print(f"sanitizers: {developer}: {why}")
        if env is not None:
            chosen = env
            break
    if chosen is None:
        print("sanitizers: no Xcode here runs its own ASan runtime. Install "
              "a current Xcode, or point DEVELOPER_DIR at one.",
              file=sys.stderr)
        return 2
    steps = sys.argv[1:] or ["install", "uitest-build"]
    zig = os.environ.get("ZIG", "zig")
    command = [zig, "build", *steps]
    if not any(a.startswith("-Dsanitize") for a in steps):
        command.append("-Dsanitize=true")
    print("sanitizers: " + " ".join(command))
    return subprocess.run(command, cwd=ROOT, env=chosen).returncode


if __name__ == "__main__":
    sys.exit(main())
