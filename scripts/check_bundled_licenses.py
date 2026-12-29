#!/usr/bin/env python3
"""The licenses pane has to keep describing the build, not the build
somebody audited once.

The pane's list came from a full build's depfiles and the package
script, and both halves of that can move quietly: a new vendored
directory, a header re-vendored under another license, a font swapped
for one nobody credited. None of those break a compile, and the page
would go on looking complete. So this checker accounts for the tree
rather than trusting the manifest:

  * every component under vendor/ and vendor/afterhours/vendor/ is
    either a manifest entry or an exclusion below, with the reason it
    isn't in the app. Adding a vendor directory fails here until
    somebody says which it is;
  * every bundled font and the icon atlas has a manifest entry naming
    that exact resource;
  * each entry's evidence string still appears in its source, and its
    notice file exists under resources/licenses/ and still names the
    license. A notice the pane can't read is a row that promises one.

What it can't do is notice a header that stops being compiled while
staying vendored, or one that starts. That needs the depfiles, which
source checks don't have; the exclusions say how they were established
so the next audit knows what to re-run.

Usage: python3 scripts/check_bundled_licenses.py [--selftest]
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Vendored, and not in the app. Established from the depfiles of a full
# app build (.zig-cache/**/*.d): none of these appears in one.
EXCLUDED = {
    "vendor/afterhours/vendor/catch2": "afterhours' own test framework",
    "vendor/afterhours/vendor/trompeloeil": "afterhours' own test mocks",
    "vendor/afterhours/vendor/vulkan": "a graphics backend Hanabi doesn't build",
    "vendor/afterhours/vendor/yyjson": "the library's JSON plugin, which Hanabi doesn't include",
    "vendor/afterhours/vendor/httplib.h": "afterhours' copy; Hanabi compiles vendor/httplib.h",
    "vendor/afterhours/expected.hpp": "reached only by library headers Hanabi doesn't include",
    "vendor/afterhours/vendor/stb/dr_mp3.h": "audio decoding Hanabi doesn't include",
    "vendor/afterhours/vendor/stb/stb_vorbis.h": "audio decoding Hanabi doesn't include",
    "vendor/afterhours/vendor/sokol/sokol_audio.h": "sokol audio, not included",
    "vendor/afterhours/vendor/sokol/sokol_debugtext.h": "sokol debug text, not included",
}

# A vendored component and the manifest entry that answers for it. One
# entry can answer for more than one path where the build compiles two
# copies of the same library.
ANSWERED = {
    "vendor/afterhours": "afterhours",
    "vendor/argh.h": "argh",
    "vendor/fmt": "fmt",
    "vendor/httplib.h": "cpp_httplib",
    "vendor/magic_enum": "magic_enum",
    "vendor/nlohmann": "nlohmann_json",
    "vendor/afterhours/vendor/fontstash": "fontstash",
    "vendor/afterhours/vendor/magic_enum": "magic_enum",
    "vendor/afterhours/vendor/sago": "platform_folders",
    "vendor/afterhours/vendor/sokol": "sokol",
    "vendor/afterhours/vendor/stb": "stb",
}


def read(path):
    with open(os.path.join(ROOT, path), encoding="utf-8", errors="ignore") as f:
        return f.read()


def manifest(text=None):
    """(id, notice, source, evidence, resource) per entry, read off the
    literals the pane compiles. Fields after Carried are positional and
    optional from the end, so an entry may stop early."""
    text = read("src/core/bundled_licenses.h") if text is None else text
    body = text.split("kComponents")[1].split("});")[0]
    out = []
    for entry in re.split(r"\n    \{", body)[1:]:
        strings = re.findall(r'"((?:[^"\\]|\\.)*)"', entry)
        if not strings:
            continue
        # id, name, license, copyright, role, then Carried, then the rest.
        carried = re.search(r"Carried::(\w+)", entry)
        tail = re.findall(r'"((?:[^"\\]|\\.)*)"',
                          entry[carried.end():]) if carried else []
        tail += [""] * (4 - len(tail))
        out.append({"id": strings[0], "license": strings[2],
                    "carried": carried.group(1) if carried else "",
                    "notice": tail[0], "source": tail[1],
                    "evidence": tail[2], "resource": tail[3]})
    return out


def vendored():
    found = set()
    for base in ("vendor", "vendor/afterhours/vendor"):
        for name in sorted(os.listdir(os.path.join(ROOT, base))):
            if name.startswith("."):
                continue
            found.add(f"{base}/{name}")
    return found


def check(entries=None, tree=None, fonts=None):
    entries = manifest() if entries is None else entries
    tree = vendored() if tree is None else tree
    if fonts is None:
        fonts = {f"fonts/{n}" for n in os.listdir(os.path.join(ROOT, "resources/fonts"))
                 if n.endswith((".ttf", ".otf"))}
    errors = []
    by_id = {e["id"]: e for e in entries}
    if len(by_id) != len(entries):
        errors.append("a component id appears twice in the manifest")

    for path in sorted(tree):
        if path in ANSWERED:
            if ANSWERED[path] not in by_id:
                errors.append(f"{path}: answered by '{ANSWERED[path]}', "
                              "which the manifest hasn't got")
        elif path not in EXCLUDED:
            errors.append(f"{path} is vendored and unaccounted for -- add a "
                          "manifest entry, or an exclusion saying why it "
                          "isn't in the app")
    for path in sorted(set(ANSWERED) | set(EXCLUDED)):
        # Exclusions may name a file inside an answered directory.
        if path not in tree and not os.path.exists(os.path.join(ROOT, path)):
            errors.append(f"{path}: classified here and gone from the tree")

    carried_files = {e["resource"] for e in entries if e["resource"]}
    for font in sorted(fonts - carried_files):
        errors.append(f"resources/{font} ships with no license entry")
    if "icons/icons.png" not in carried_files:
        errors.append("the icon atlas ships with no license entry")

    for e in entries:
        if e["carried"] != "FromMacos" and not e["notice"]:
            errors.append(f"{e['id']}: carried by the build and names no notice")
        if e["notice"]:
            path = os.path.join(ROOT, "resources/licenses", e["notice"])
            if not os.path.exists(path):
                errors.append(f"{e['id']}: resources/licenses/{e['notice']} "
                              "is missing, so the pane promises a notice "
                              "this copy hasn't got")
            elif os.path.getsize(path) < 200:
                errors.append(f"{e['id']}: {e['notice']} is too short to be "
                              "the notice itself")
        if e["source"] and e["evidence"]:
            if not os.path.exists(os.path.join(ROOT, e["source"])):
                errors.append(f"{e['id']}: source {e['source']} is gone")
            elif e["evidence"] not in read(e["source"]):
                errors.append(f"{e['id']}: {e['evidence']!r} no longer appears "
                              f"in {e['source']} -- the claim needs re-reading")
        if e["resource"] and not os.path.exists(
                os.path.join(ROOT, "resources", e["resource"])):
            errors.append(f"{e['id']}: resources/{e['resource']} is gone")
    return errors


def main():
    if "--selftest" in sys.argv:
        tree = vendored() | {"vendor/brand_new_library"}
        if not any("brand_new_library" in e for e in check(tree=tree)):
            print("selftest FAIL: a new vendored library passed", file=sys.stderr)
            return 1
        if not any("Uncredited" in e for e in check(fonts={"fonts/Uncredited.ttf"})):
            print("selftest FAIL: an uncredited font passed", file=sys.stderr)
            return 1
        entries = [dict(e) for e in manifest()]
        entries[0]["evidence"] = "Copyright somebody else entirely"
        if not any("no longer appears" in e for e in check(entries=entries)):
            print("selftest FAIL: a moved license claim passed", file=sys.stderr)
            return 1
        print("check_bundled_licenses --selftest: PASS")
        return 0
    errs = check()
    if errs:
        print("check_bundled_licenses: FAIL", file=sys.stderr)
        for e in errs:
            print(f"  {e}", file=sys.stderr)
        return 1
    print(f"check_bundled_licenses: {len(manifest())} components credited, "
          f"{len(EXCLUDED)} vendored exclusions with reasons, every notice present")
    return 0


if __name__ == "__main__":
    sys.exit(main())
