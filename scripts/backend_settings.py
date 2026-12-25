#!/usr/bin/env python3
"""Preflight for .settings.json, before a build is worth starting.

The app's parser (src/api/backend_endpoints.cpp) is the authority. This
mirrors its search order and refusals closely enough that `make live` can
say no in a second, and it prints only an endpoint id -- never a host, an
app id or a token.
"""
import json
import os
import re
import sys


def repo_root(start):
    at = os.path.realpath(start)
    while True:
        if os.path.exists(os.path.join(at, ".git")):
            return at
        parent = os.path.dirname(at)
        if parent == at:
            return None
        at = parent


def candidates(cwd, root):
    explicit = os.environ.get("HANABI_SETTINGS_JSON", "")
    if explicit:
        return [explicit]
    out = []
    places = [cwd, os.path.join(root, "output")]
    for place in (cwd, os.path.join(root, "output")):
        found = repo_root(place)
        if found:
            places.append(found)
    for place in places:
        path = os.path.realpath(os.path.join(place, ".settings.json"))
        if path not in out:
            out.append(path)
    return out


def find(cwd, root):
    for path in candidates(cwd, root):
        if os.path.isfile(path):
            return path
    return None


HOST = re.compile(r"^[^ /?#@\t\r\n]+$")
def bare_host(value, port=True):
    if not isinstance(value, str) or not HOST.match(value) or len(value) > 253:
        return False
    if ":" not in value:
        return True
    if not port or value.count(":") != 1:
        return False
    host, number = value.rsplit(":", 1)
    return bool(host) and number.isdigit() and 1 <= int(number) <= 65535


def validate(path):
    """(settings, error). Errors name fields, never values."""
    try:
        with open(path, encoding="utf-8") as handle:
            root = json.load(handle)
    except (OSError, ValueError):
        return None, "the file is not valid JSON"
    if not isinstance(root, dict):
        return None, "the top level must be an object"
    # Appearance keys pass through unjudged: the app drops a bad one on
    # its own and says so, so refusing a launch over a theme name here
    # would be stricter than the program this is a preflight for. Stores
    # and web panels pass through for their own reasons -- this preflight
    # decides whether a live launch has a socket to talk to, and neither
    # a catalog nor somebody's link is part of that answer. Chat
    # providers pass through too: the app drops a bad row on its own, and
    # this script never needs to see a key to answer its question.
    if set(root) - {"default_endpoint", "endpoints", "layout_file", "stores",
                    "web_panels", "chat_providers", "theme",
                    "background_kind", "shader_preset", "text_scale",
                    "icon_theme", "per_thread_themes"}:
        return None, "the top level has an unknown key"
    if not isinstance(root.get("layout_file", ""), str):
        return None, '"layout_file" must be a string path, or empty'
    rows = root.get("endpoints")
    if not isinstance(rows, list) or not rows:
        return None, '"endpoints" must be a non-empty array'
    seen = set()
    for i, row in enumerate(rows):
        at = f"endpoints[{i}]"
        if not isinstance(row, dict):
            return None, f"{at} must be an object"
        kind = row.get("type", "")
        if kind not in ("journal", "http"):
            # Same rule as the app: older spellings settle by shape, and
            # no old name needs to live here to recognize the fields.
            journal_shape = {"host", "mint_host", "verifier"} <= set(row)
            http_shape = "base_url" in row
            if journal_shape and not http_shape:
                kind = "journal"
            elif http_shape and not journal_shape:
                kind = "http"
            else:
                return None, (f'{at} doesn\'t describe a usable endpoint; set '
                              '"type" to "journal" with "host", "mint_host" and '
                              '"verifier", or to "http" with "base_url"')
            row["type"] = kind
        own = ({"base_url", "token"} if kind == "http" else
               {"host", "mint_host", "verifier", "app_id", "proxy_host",
                "proxy_port", "validity_secs", "web_origin", "web_verifier",
                "credential_kind", "credential_header", "auth_cookie",
                "csrf_header", "app_id_header", "app_id_state_header",
                "error_code_header", "mint_path", "wire_names", "wire_aliases",
                "wire_prefixes", "wire_tokens", "wire_queries",
                "link_preview_urls", "file_image_path"})
        if set(row) - {"id", "name", "type", "web_base_url"} - own:
            return None, f"{at} has an unknown or wrong-type key"
        ident, name = row.get("id"), row.get("name")
        if not isinstance(ident, str) or not re.fullmatch(r"[A-Za-z0-9._-]{1,64}", ident):
            return None, f'{at}."id" is not a usable id'
        if ident in ("mock", "environment", "default") or ident in seen:
            return None, f'{at}."id" is reserved or repeated'
        seen.add(ident)
        if not isinstance(name, str) or not name or len(name) > 80:
            return None, f'{at}."name" must be a short name'
        web = row.get("web_base_url", "")
        if web and not (isinstance(web, str) and web.startswith(("http://", "https://"))):
            return None, f'{at}."web_base_url" must be a URL or empty'
        if kind == "http":
            base = row.get("base_url")
            if not isinstance(base, str) or not base.startswith(("http://", "https://")):
                return None, f'{at}."base_url" must be a URL'
            if not isinstance(row.get("token", ""), str):
                return None, f'{at}."token" must be a string'
            continue
        for key in ("host", "mint_host"):
            if not bare_host(row.get(key)):
                return None, f'{at}."{key}" must be a bare host[:port]'
        verifier = row.get("verifier")
        if not isinstance(verifier, str) or not verifier or any(c.isspace() for c in verifier):
            return None, f'{at}."verifier" must be one service identity'
        app_id = row.get("app_id", "")
        if not isinstance(app_id, str) or (app_id and not (app_id.isdigit() and len(app_id) <= 20)):
            return None, f'{at}."app_id" must be digits as a string'
        if not bare_host(row.get("proxy_host", "127.0.0.1"), port=False):
            return None, f'{at}."proxy_host" must be a bare host'
        origin = row.get("web_origin", "")
        if origin and not bare_host(origin):
            return None, f'{at}."web_origin" must be a bare host[:port] or empty'
        web_verifier = row.get("web_verifier", "")
        if bool(origin) != bool(web_verifier) or not isinstance(web_verifier, str) or any(c.isspace() for c in web_verifier):
            return None, f'{at} needs "web_origin" and "web_verifier" together, or neither'
        for key in ("credential_kind", "credential_header", "auth_cookie",
                    "csrf_header", "app_id_header", "app_id_state_header",
                    "error_code_header"):
            value = row.get(key, "")
            if value and not (isinstance(value, str) and re.fullmatch(r"[A-Za-z0-9._-]{1,128}", value)):
                return None, f'{at}."{key}" is not a usable wire name'
        mint_path = row.get("mint_path", "")
        if mint_path and not (isinstance(mint_path, str) and mint_path.startswith("/")
                              and len(mint_path) <= 512 and not any(c.isspace() or c == "#" for c in mint_path)
                              and "{verifier}" in mint_path and "{validity}" in mint_path):
            return None, f'{at}."mint_path" must carry {{verifier}} and {{validity}}'
        for key in ("wire_names", "wire_aliases", "wire_prefixes", "wire_tokens",
                    "wire_queries", "link_preview_urls"):
            value = row.get(key, {})
            if not isinstance(value, dict) or any(
                    not name or len(name) > 128 or not isinstance(v, str)
                    or not v or len(v) > 8192 for name, v in value.items()):
                return None, f'{at}."{key}" must map names to non-empty strings'
        image_path = row.get("file_image_path", "")
        if image_path and not (isinstance(image_path, str) and image_path.startswith("/")
                               and not any(c.isspace() for c in image_path)):
            return None, f'{at}."file_image_path" must be an absolute path or empty'
        for key, lo, hi in (("proxy_port", 1, 65535), ("validity_secs", 1, 2147483647)):
            value = row.get(key)
            if value is not None and (not isinstance(value, int) or isinstance(value, bool)
                                      or not lo <= value <= hi):
                return None, f'{at}."{key}" is out of range'
    default = root.get("default_endpoint", "")
    if not isinstance(default, str):
        return None, '"default_endpoint" must be a string'
    default = default or rows[0]["id"]
    if default != "mock" and default not in seen:
        return None, '"default_endpoint" names no endpoint in the file'
    root["default_endpoint"] = default
    return root, None


def main(argv):
    mode = argv[1] if len(argv) > 1 else "--find"
    cwd = argv[2] if len(argv) > 2 else os.getcwd()
    root = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    path = find(cwd, root)
    if path is None:
        return 3
    if mode == "--find":
        print(path)
        return 0
    settings, error = validate(path)
    if error:
        print(f".settings.json: {error} ({path})", file=sys.stderr)
        return 2
    if mode != "--live":
        return 0
    rows = {row["id"]: row for row in settings["endpoints"]}
    wanted = os.environ.get("HANABI_BACKEND_ENDPOINT", "")
    if wanted == "default":
        wanted = settings["default_endpoint"]
    if wanted:
        chosen = wanted
    elif settings["default_endpoint"] in rows and \
            rows[settings["default_endpoint"]].get("type", "journal") == "journal":
        chosen = settings["default_endpoint"]
    else:
        chosen = next((row["id"] for row in settings["endpoints"]
                       if row.get("type", "journal") == "journal"), "")
    if chosen not in rows or rows[chosen].get("type", "journal") != "journal":
        print(".settings.json: live needs a journal socket endpoint; "
              "the chosen endpoint is not one", file=sys.stderr)
        return 2
    print(chosen)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
