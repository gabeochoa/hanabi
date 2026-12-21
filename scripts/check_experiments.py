#!/usr/bin/env python3
"""A live experiment must have a call site, and a dead one must not draw.

Labs is the easiest pane in an app to fill with switches that move nothing:
the registry is a list, the pane draws the list, and nobody notices that
the feature behind a row was never built. The reference has 85 cases and
Hanabi has a handful of live experiments, so this gate is what keeps the
rest from arriving as decoration.

The rule: every Live case in src/ui/experiments.h names what its call site
looks like, and that text must appear outside the registry and the settings
sheet. A case with no feature stays NotBuilt or Unavailable, which the pane
hides and Debug still lists. A web-following case is exempt from the call
site -- the web owns it, and its row is a readout -- but it must name its
slug.

Usage: python3 scripts/check_experiments.py [--selftest]
"""

import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHEET = {"src/ui/experiments.h", "src/ecs/settings_system.h"}


def cases(text=None):
    if text is None:
        text = open(os.path.join(ROOT, "src/ui/experiments.h"),
                    encoding="utf-8").read()
    body = text.split("kCases")[1].split("}};")[0]
    out = []
    for block in re.findall(r'\{"(\w+)",\s*"(?:[^"\\]|\\.)*",(.*?)\}', body, re.S):
        key, rest = block
        avail = re.search(r"Availability::(\w+)", rest)
        strings = re.findall(r'"((?:[^"\\]|\\.)*)"', rest)
        # detail, then optionally the web slug and the call site
        out.append({
            "key": key,
            "availability": avail.group(1) if avail else "Live",
            "slug": strings[1] if len(strings) > 1 else "",
            "call_site": strings[2] if len(strings) > 2 else "",
        })
    return out


def readers(token):
    out = subprocess.run(["grep", "-rlF", token, "src"], cwd=ROOT,
                         capture_output=True, text=True).stdout.split()
    return [f for f in out if f not in SHEET]


def check(found=None, find=readers):
    found = cases() if found is None else found
    errors = []
    if not found:
        return ["no experiment cases parsed -- the registry moved"]
    for case in found:
        if case["slug"]:
            continue  # the web owns it; the row is a readout
        if case["availability"] != "Live":
            if case["call_site"]:
                errors.append(
                    f"{case['key']}: not live, but names a call site. "
                    f"Either the feature exists or it does not.")
            continue
        if not case["call_site"]:
            errors.append(
                f"{case['key']}: live with no call site named. A switch "
                f"nothing obeys is decoration; mark it NotBuilt instead.")
        elif not find(case["call_site"]):
            errors.append(
                f"{case['key']}: call site {case['call_site']!r} appears "
                f"nowhere outside the registry and the settings sheet")
    return errors


def main():
    if "--selftest" in sys.argv:
        dead = [{"key": "ghost", "availability": "Live", "slug": "",
                 "call_site": "ghost_enabled()"}]
        if not check(dead, find=lambda _t: []):
            print("selftest FAIL: a dead switch passed", file=sys.stderr)
            return 1
        unnamed = [{"key": "ghost", "availability": "Live", "slug": "",
                    "call_site": ""}]
        if not check(unnamed, find=lambda _t: ["src/x.h"]):
            print("selftest FAIL: an unnamed call site passed", file=sys.stderr)
            return 1
        if check([{"key": "later", "availability": "NotBuilt", "slug": "",
                   "call_site": ""}], find=lambda _t: []):
            print("selftest FAIL: a not-built case was refused", file=sys.stderr)
            return 1
        print("check_experiments --selftest: PASS")
        return 0
    errors = check()
    if errors:
        print("check_experiments: FAIL", file=sys.stderr)
        for e in errors:
            print(f"  {e}", file=sys.stderr)
        return 1
    found = cases()
    live = sum(1 for c in found if c["availability"] == "Live")
    web = sum(1 for c in found if c["slug"])
    print(f"check_experiments: {len(found)} cases, {live} live with a call "
          f"site, {web} following the web, the rest hidden")
    return 0


if __name__ == "__main__":
    sys.exit(main())
