#!/usr/bin/env python3
"""Make sure the local settings file names one web panel, and nothing else.

    python3 scripts/open_web_panel.py --id notes --name Notes \\
        --url https://notes.example.com/ --width 920

A make target in the gitignored `.makefile.local` runs this before it
launches anything, so a page somebody wants beside their conversations is
one word from a fresh clone. The address arrives as an argument from that
local target. This script doesn't know any address of its own, and it never
prints one, because a shared link isn't something a build log should keep.

An id that's already in the file is left exactly as it is. Somebody who
pasted a deeper link by hand meant it, and a setup step that quietly put
the front page back would be worse than no setup step at all. Everything
else in the file survives too: endpoints, tokens, the look, all of it.
"""

import argparse
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from backend_settings import find  # noqa: E402


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--id", required=True)
    parser.add_argument("--name", required=True)
    parser.add_argument("--url", required=True)
    parser.add_argument("--width", type=int, default=920)
    parser.add_argument("--cwd", default=os.getcwd())
    args = parser.parse_args(argv[1:])

    root = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    path = find(args.cwd, root)
    settings = {}
    if path is not None:
        try:
            with open(path, encoding="utf-8") as handle:
                settings = json.load(handle)
        except (OSError, ValueError):
            print(f".settings.json: the file is not valid JSON, so nothing "
                  f"was changed ({path})", file=sys.stderr)
            return 2
        if not isinstance(settings, dict):
            print(f".settings.json: the top level must be an object, so "
                  f"nothing was changed ({path})", file=sys.stderr)
            return 2
    else:
        # A panel on its own is a whole settings file. The app doesn't make
        # somebody describe a backend before they can open a page.
        path = os.path.join(root, ".settings.json")

    panels = settings.get("web_panels", [])
    if not isinstance(panels, list):
        print(f'.settings.json: "web_panels" must be an array, so nothing '
              f"was changed ({path})", file=sys.stderr)
        return 2
    if any(isinstance(row, dict) and row.get("id") == args.id for row in panels):
        print(f"==> web panel {args.id}: already in .settings.json, left as it is")
        return 0

    panels.append({"id": args.id, "name": args.name, "url": args.url,
                   "placement": "panel", "width": args.width})
    settings["web_panels"] = panels

    # Whole file or no file, and the permissions it already had. This one
    # can hold a token beside the panel, so a torn write would cost more
    # than the panel.
    directory = os.path.dirname(path) or "."
    mode = os.stat(path).st_mode & 0o777 if os.path.exists(path) else 0o600
    handle, temporary = tempfile.mkstemp(dir=directory, prefix=".settings.")
    try:
        with os.fdopen(handle, "w", encoding="utf-8") as out:
            json.dump(settings, out, indent=2)
            out.write("\n")
        os.chmod(temporary, mode)
        os.replace(temporary, path)
    except BaseException:
        if os.path.exists(temporary):
            os.unlink(temporary)
        raise
    print(f"==> web panel {args.id}: added to .settings.json")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
