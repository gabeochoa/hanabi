#!/usr/bin/env python3
"""Make sure the local settings file names one web panel, and nothing else.

    python3 scripts/open_web_panel.py --id notes --name Notes \\
        --url https://notes.example.com/ --width 920 \\
        --link home Home / --link spaces Spaces /spaces

A make target in the gitignored `.makefile.local` runs this before it
launches anything, so a page somebody wants beside their conversations is
one word from a fresh clone. The address arrives as an argument from that
local target. This script doesn't know any address of its own, and it never
prints one, because a shared link isn't something a build log should keep.

An id that's already in the file keeps its address, its name and every
link it already has. Somebody who pasted a deeper link by hand meant it,
and a setup step that quietly put the front page back would be worse than
no setup step at all. What it does gain is any link id it doesn't have
yet, because a row written before links existed shouldn't leave the
sidebar with one row where the target now names four. Everything else in
the file survives too: endpoints, tokens, the look, all of it.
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
    parser.add_argument("--link", action="append", default=[], nargs=3,
                        metavar=("ID", "NAME", "PATH"),
                        help="one sidebar row under the panel; repeat it")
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
    # The target's links, first spelling of an id winning. The app is the
    # validator -- it refuses a path with a query or another host in it, in
    # words, at launch -- so this doesn't keep a second copy of that rule.
    wanted = []
    for link_id, name, link_path in args.link:
        if all(link["id"] != link_id for link in wanted):
            wanted.append({"id": link_id, "name": name, "path": link_path})

    held = next((row for row in panels
                 if isinstance(row, dict) and row.get("id") == args.id), None)
    if held is not None:
        links = held.get("links", [])
        if not isinstance(links, list):
            print(f'.settings.json: this panel\'s "links" must be an array, '
                  f"so nothing was changed ({path})", file=sys.stderr)
            return 2
        have = {link.get("id") for link in links if isinstance(link, dict)}
        missing = [link for link in wanted if link["id"] not in have]
        if not missing:
            print(f"==> web panel {args.id}: already in .settings.json, "
                  f"left as it is")
            return 0
        # Appended, never rewritten: the address, the name and the links
        # already there are exactly what they were.
        held["links"] = links + missing
        said = (f"==> web panel {args.id}: added "
                f"{', '.join(link['id'] for link in missing)} to the row "
                f"already in .settings.json")
    else:
        row = {"id": args.id, "name": args.name, "url": args.url,
               "placement": "panel", "width": args.width}
        if wanted:
            row["links"] = wanted
        panels.append(row)
        said = f"==> web panel {args.id}: added to .settings.json"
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
    print(said)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
