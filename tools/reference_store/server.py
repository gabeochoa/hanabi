#!/usr/bin/env python3
"""The reference Hanabi plugin store.

Pure standard library, no account system, and small enough to copy. It speaks
docs/STORE_API.md exactly: a store document, a catalog, one detail per plugin,
the plugins' own static files, and install records that survive the server in
a JSON file. Point Hanabi at it from Settings > Store, or for one launch:

    python3 tools/reference_store/server.py --port 8791
    HANABI_STORE_URLS=http://127.0.0.1:8791 ./output/hanabi.exe

Install records belong to a bearer token when one is sent, and to one local
account when none is. That split is what lets the tests prove two people don't
share installs without inventing a login; a real store should authenticate the
token rather than believing it.
"""

import argparse
import hashlib
import json
import mimetypes
import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlparse

ROOT = Path(__file__).resolve().parent
PLACEMENTS = {"sidebar", "panel", "picture_in_picture"}
PERMISSIONS = {
    "thread.read", "theme.read", "storage", "composer.insert",
    "clipboard.write", "ui.toast", "links.open",
}
MAX_BODY = 64 * 1024
MAX_LIMIT = 200


def load_catalog(path):
    document = json.loads(Path(path).read_text(encoding="utf-8"))
    plugins = document["plugins"]
    ids = [p["id"] for p in plugins]
    if len(set(ids)) != len(ids):
        raise SystemExit("catalog.json has two plugins with one id")
    return document


class Installs:
    """Install records by account, written through on every change.

    The file is replaced by rename, so a server stopped mid-write leaves the
    previous whole file rather than half of the next one.
    """

    def __init__(self, path):
        self.path = Path(path) if path else None
        self.lock = threading.Lock()
        self.accounts = {}
        if self.path and self.path.is_file():
            try:
                held = json.loads(self.path.read_text(encoding="utf-8"))
                if isinstance(held, dict):
                    self.accounts = held
            except (OSError, ValueError):
                pass  # an unreadable state file starts empty, it doesn't refuse to serve

    def _save(self):
        if not self.path:
            return
        self.path.parent.mkdir(parents=True, exist_ok=True)
        temporary = self.path.with_suffix(self.path.suffix + ".tmp")
        temporary.write_text(json.dumps(self.accounts, indent=2, sort_keys=True) + "\n",
                             encoding="utf-8")
        os.replace(temporary, self.path)

    def list(self, account):
        with self.lock:
            return [dict(r) for r in self.accounts.get(account, {}).values()]

    def put(self, account, record):
        """Store a record when it wins. Returns the record that stands.

        Newer wins and a tombstone wins a tie, which is the same rule the
        client merges by -- the two sides can't disagree about a sync.
        """
        with self.lock:
            mine = self.accounts.setdefault(account, {})
            held = mine.get(record["plugin_id"])
            wins = held is None or record["updated_at_ms"] > held["updated_at_ms"] or (
                record["updated_at_ms"] == held["updated_at_ms"]
                and record.get("deleted") and not held.get("deleted"))
            if wins:
                mine[record["plugin_id"]] = record
                self._save()
                return dict(record)
            return dict(held)


def clean_record(plugin_id, body, known):
    """One install record this store is willing to keep, or a reason."""
    if not isinstance(body, dict):
        return None, "the body must be a JSON object"
    if body.get("plugin_id") != plugin_id:
        return None, "plugin_id must match the path"
    if plugin_id not in known:
        return None, "no such plugin"
    at = body.get("updated_at_ms")
    if not isinstance(at, int) or isinstance(at, bool) or at < 0:
        return None, "updated_at_ms must be a non-negative whole number"
    placements = body.get("placements", [])
    permissions = body.get("consented_permissions", [])
    if not isinstance(placements, list) or any(p not in PLACEMENTS for p in placements):
        return None, "placements must name known placements"
    if not isinstance(permissions, list) or any(p not in PERMISSIONS for p in permissions):
        return None, "consented_permissions must name known permissions"
    version = body.get("version", "")
    if not isinstance(version, str) or len(version) > 64:
        return None, "version must be a short string"
    return {
        "plugin_id": plugin_id,
        "version": version,
        "placements": sorted(set(placements)),
        "consented_permissions": sorted(set(permissions)),
        "updated_at_ms": at,
        "deleted": bool(body.get("deleted", False)),
    }, ""


def matches(plugin, query):
    words = query.lower().split()
    hay = " ".join([plugin.get("id", ""), plugin.get("name", ""),
                    plugin.get("summary", ""), plugin.get("author", ""),
                    *plugin.get("tags", [])]).lower()
    return all(word in hay for word in words)


def make_handler(catalog, installs, token=""):
    plugins = {p["id"]: p for p in catalog["plugins"]}

    class Handler(BaseHTTPRequestHandler):
        server_version = "HanabiReferenceStore/1"

        def log_message(self, fmt, *args):
            pass  # a quiet local tool; the tests read answers, not logs

        def answer(self, status, body, kind="application/json"):
            if isinstance(body, (dict, list)):
                body = (json.dumps(body) + "\n").encode("utf-8")
            elif isinstance(body, str):
                body = body.encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            # Plugin code and install records shouldn't sit in a shared cache.
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def fail(self, status, message):
            self.answer(status, {"error": {"code": "store_error", "message": message}})

        def account(self):
            """The account a request speaks for, or None when it can't.

            With --token the store has one account and every install request
            must carry it. Without, a bearer token still separates accounts --
            hashed, so the state file never holds the token itself.
            """
            header = self.headers.get("Authorization", "")
            sent = header[7:].strip() if header.startswith("Bearer ") else ""
            if token:
                return "account" if sent == token else None
            return hashlib.sha256(sent.encode()).hexdigest()[:24] if sent else "local"

        def do_GET(self):
            parsed = urlparse(self.path)
            path = unquote(parsed.path)
            query = parse_qs(parsed.query)
            if path in ("/", "/index.html"):
                names = ", ".join(p["name"] for p in catalog["plugins"])
                return self.answer(200, "Hanabi Reference Store: %s\n"
                                   "Add this URL in Hanabi under Settings > Store.\n" % names,
                                   "text/plain; charset=utf-8")
            if path == "/api/v1/store":
                return self.answer(200, catalog["store"])
            if path == "/api/v1/plugins":
                try:
                    limit = int(query.get("limit", [MAX_LIMIT])[0])
                    offset = int(query.get("offset", [0])[0])
                except ValueError:
                    return self.fail(400, "limit and offset must be whole numbers")
                if limit < 1 or offset < 0:
                    return self.fail(400, "limit must be positive and offset can't be negative")
                limit = min(limit, MAX_LIMIT)
                found = [p for p in catalog["plugins"]
                         if matches(p, query.get("query", [""])[0])]
                page = found[offset:offset + limit]
                # A catalog row is the detail without its long description.
                rows = [{k: v for k, v in p.items() if k != "description"} for p in page]
                return self.answer(200, {"plugins": rows, "total": len(found),
                                         "truncated": offset + len(page) < len(found)})
            if path.startswith("/api/v1/plugins/"):
                plugin = plugins.get(path.removeprefix("/api/v1/plugins/").strip("/"))
                return self.answer(200, plugin) if plugin else self.fail(404, "no such plugin")
            if path == "/api/v1/installs":
                account = self.account()
                if account is None:
                    return self.fail(401, "this store needs its bearer token for installs")
                return self.answer(200, {"installs": installs.list(account)})
            if path.startswith("/plugins/"):
                return self.static(path.removeprefix("/plugins/"))
            return self.fail(404, "no such route")

        def static(self, relative):
            # Resolve first, then check containment: a plugin path shouldn't be
            # able to walk out of the plugins directory with .. or a symlink.
            base = (ROOT / "plugins").resolve()
            target = (base / relative).resolve()
            if target != base and base not in target.parents:
                return self.fail(404, "no such file")
            if target.is_dir():
                target = target / "index.html"
            if not target.is_file():
                return self.fail(404, "no such file")
            kind = mimetypes.guess_type(target.name)[0] or "application/octet-stream"
            if kind.startswith("text/") or kind in ("application/javascript", "image/svg+xml"):
                kind += "; charset=utf-8"
            self.answer(200, target.read_bytes(), kind)

        def do_PUT(self):
            path = unquote(urlparse(self.path).path)
            if not path.startswith("/api/v1/installs/"):
                return self.fail(404, "no such route")
            account = self.account()
            if account is None:
                return self.fail(401, "this store needs its bearer token for installs")
            length = int(self.headers.get("Content-Length") or 0)
            if length <= 0 or length > MAX_BODY:
                return self.fail(413, "the install record is missing or too large")
            try:
                body = json.loads(self.rfile.read(length))
            except ValueError:
                return self.fail(400, "the body isn't JSON")
            plugin_id = path.removeprefix("/api/v1/installs/").strip("/")
            record, why = clean_record(plugin_id, body, plugins)
            if record is None:
                return self.fail(404 if why == "no such plugin" else 400, why)
            self.answer(200, installs.put(account, record))

        do_HEAD = do_GET

    return Handler


def serve(host, port, state, token="", catalog_path=None):
    catalog = load_catalog(catalog_path or ROOT / "catalog.json")
    server = ThreadingHTTPServer((host, port), make_handler(catalog, Installs(state), token))
    server.daemon_threads = True
    return server


def main():
    parser = argparse.ArgumentParser(description="The reference Hanabi plugin store")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8791)
    parser.add_argument("--state", default=str(ROOT / ".state.json"),
                        help="where install records live (empty keeps them in memory)")
    parser.add_argument("--token", default=os.environ.get("HANABI_REFERENCE_STORE_TOKEN", ""),
                        help="require this bearer token for install records")
    parser.add_argument("--catalog", default=str(ROOT / "catalog.json"))
    args = parser.parse_args()
    server = serve(args.host, args.port, args.state, args.token, args.catalog)
    print("Hanabi Reference Store at http://%s:%d" % server.server_address[:2], flush=True)
    print("Add that URL in Hanabi under Settings > Store. Ctrl-C stops it.", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
