#!/usr/bin/env python3
"""Make sure the local settings file names one native chat provider.

    python3 scripts/open_chat_provider.py

The `make muse` target runs this before it launches anything. The provider
is an ordinary OpenAI-compatible server: `MUSE_BASE_URL` names it, or
`http://127.0.0.1:8000/v1` stands in for a server running on this Mac,
and `MUSE_MODEL` names the model or `muse-spark` does. There's no
private address anywhere in this script, and it doesn't print the one
it was given, because a build log shouldn't keep it.

The key itself never goes near the file. The row names the environment
variable it lives in, `MUSE_API_KEY`, and Hanabi reads that at request
time. A row already in `.settings.json` keeps every value it has and
gains only the fields it's missing, so a model somebody picked by hand
survives the next `make muse`. Web panels, endpoints, tokens and the
look all survive too.
"""

import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from backend_settings import find  # noqa: E402


def main(argv):
    root = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    path = find(os.getcwd(), root)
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
        # A provider on its own is a whole settings file. The app doesn't
        # make somebody describe a backend before they can chat.
        path = os.path.join(root, ".settings.json")

    providers = settings.get("chat_providers", [])
    if not isinstance(providers, list):
        print(f'.settings.json: "chat_providers" must be an array, so '
              f"nothing was changed ({path})", file=sys.stderr)
        return 2

    wanted = {
        "id": "muse",
        "name": "Muse",
        "kind": "openai_compat",
        "base_url": os.environ.get("MUSE_BASE_URL") or "http://127.0.0.1:8000/v1",
        "api_key_env": "MUSE_API_KEY",
        "model": os.environ.get("MUSE_MODEL") or "muse-spark",
    }
    held = next((row for row in providers
                 if isinstance(row, dict) and row.get("id") == "muse"), None)
    if held is not None:
        missing = []
        for key, value in wanted.items():
            if key in held:
                continue
            # The app refuses a row with both key spellings, and a row
            # that lists its models already names one.
            if key == "api_key_env" and "api_key" in held:
                continue
            if key == "model" and held.get("models"):
                continue
            held[key] = value
            missing.append(key)
        if not missing:
            print("==> chat provider muse: already in .settings.json, "
                  "left as it is")
            return 0
        said = ("==> chat provider muse: filled in "
                f"{', '.join(missing)} on the row already in .settings.json")
    else:
        providers.append(wanted)
        said = "==> chat provider muse: added to .settings.json"
    settings["chat_providers"] = providers

    # Whole file or no file, and the permissions it already had. This
    # one can hold a token beside the provider, so a torn write would
    # cost more than the row.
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
