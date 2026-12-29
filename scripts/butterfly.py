#!/usr/bin/env python3
"""Butterfly: every service Hanabi talks to, held in one small process.

Hanabi used to take its services from a local settings file, which meant the
client held the addresses, the keys and the rules for reaching each one.
Butterfly takes that job over. The client is told exactly one thing -- where
Butterfly is -- and Butterfly answers with a discovery document in the shape
the client already parses, then carries the traffic itself.

Providers live one to a file in a providers directory
(~/.config/hanabi/providers by default), and an older .settings.json still
works beside them. There are four kinds:

  * ``pelican`` is a journal backend. Butterfly runs a TCP forward-proxy
    listener for it and rewrites the discovery document's proxy address to
    itself, then forwards bytes to the configured upstream proxy without
    looking at them. Asks, cards and streaming keep their full fidelity
    because nothing is translated. The honest ceiling is worth naming: the
    configuration and the traffic live here, but the client still speaks the
    journal protocol through Butterfly. A pelican provider may also carry
    ``"type": "http"`` with a base URL; that endpoint keeps pointing at its
    own origin, because the HTTP client derives its auth routes from the
    origin and a path prefix here would quietly break signing in.
  * ``muse`` is the Gadget bridge (scripts/muse_gadget_bridge.py), usually
    on http://127.0.0.1:18610/v1. Completions and models proxy like any
    other provider, and so do the Spaces and widget-state routes the client
    derives from the base address, which would otherwise point at a prefix
    of Butterfly that serves neither.
  * ``openai_compat`` is any server speaking the widely used chat
    completions API. The key comes from an environment variable, a key file
    or the provider file itself; Butterfly injects it on the way out and
    cuts it out of anything the server echoes back, so the client never
    holds a key and no log line here contains one.
  * ``butterfly_remote`` is another Butterfly, on a studio machine or across
    a private network. Its chat providers fold in under prefixed ids and its
    journal endpoints stay selectable, with their proxy still pointing at
    the remote Butterfly. Federation goes exactly one hop: a remote's own
    remotes are left out, and the service list says so.

The discovery document deserves a sentence of its own. The settings parser
in the client refuses a top-level key it doesn't know -- the right rule for
a file somebody typed -- and it reads the look as flat keys rather than an
"appearance" group. So ``GET /api/butterfly/settings`` answers with nothing
but keys that parser accepts, and the service list lives beside it at
``GET /api/butterfly/providers``. A client that would rather make one
request can ask for ``settings?butterfly=1`` and strip the ``butterfly``
key before handing the rest to the parser. Empty lists stay out entirely,
because the parser refuses an empty endpoints array, and a chat id is only
offered on a loopback address, because the parser drops any row that asks
for one elsewhere.

One handler serves both transports: TCP HTTP for the client and the
network, and a Unix socket for the command line and anything local that
would rather not hold a port. An optional bearer token guards every route on
both. Listening beyond loopback without a token refuses to start unless
``--allow-open`` says the network is trusted, and the pelican forward proxy
gets the same warning out loud, because raw bytes can't carry a token and an
open forward proxy is exactly what it sounds like.

Configuration reloads by checking file times on each request. That's cheap,
it needs no watcher thread, and it means dropping a provider file in the
folder is the whole install step.

Standard library only, Python 3.9 and up.
"""

import argparse
import contextlib
import errno
import hashlib
import hmac
import http.client
import ipaddress
import json
import os
import re
import secrets
import select
import socket
import socketserver
import ssl
import sys
import tempfile
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

VERSION = 1
DEFAULT_LISTEN = "127.0.0.1:18620"
DEFAULT_PROXY_PORT = 18621
MUSE_BASE_URL = "http://127.0.0.1:18610/v1"
MUSE_MODEL = "muse-spark"
KINDS = ("pelican", "muse", "openai_compat", "butterfly_remote")
CHAT_KINDS = ("muse", "openai_compat")

# The parser in src/api/backend_endpoints.cpp is the authority for every
# limit here. Ids may hold letters, digits, dots, dashes and underscores, up
# to 64 bytes, which is what lets a federated id use a double dash; the chat
# identity in src/core/chat_provider_id.h counts the provider's length, so
# the separator never has to be guessed at. Sizes are bytes, not characters,
# because that's what a C++ string measures.
_ID = re.compile(r"[A-Za-z0-9._-]{1,64}\Z")
_RESERVED = {"mock", "environment", "default"}
_ENV_NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_]{0,127}\Z")
_WIRE_NAME = re.compile(r"[A-Za-z0-9._-]{1,128}\Z")
_TOP_KEYS = {"default_endpoint", "endpoints", "layout_file", "stores",
             "web_panels", "chat_providers", "theme", "background_kind",
             "shader_preset", "text_scale", "icon_theme", "per_thread_themes"}
_APPEARANCE_KEYS = ("theme", "background_kind", "shader_preset", "text_scale",
                    "icon_theme", "per_thread_themes")
_SOCKET_KEYS = {"host", "mint_host", "verifier", "app_id", "proxy_host",
                "proxy_port", "validity_secs", "web_origin", "web_verifier",
                "credential_kind", "credential_header", "auth_cookie",
                "csrf_header", "app_id_header", "app_id_state_header",
                "error_code_header", "mint_path", "wire_names", "wire_aliases",
                "wire_prefixes", "wire_tokens", "wire_queries",
                "link_preview_urls", "file_image_path"}
_HTTP_KEYS = {"base_url", "token"}
_CHAT_KEYS = {"base_url", "url", "api_key", "api_key_env", "api_key_file",
              "model", "models", "send_chat_id"}
_REMOTE_KEYS = {"url", "base_url", "token", "token_env", "token_file"}
_COMMON_KEYS = {"id", "name", "kind"}
_MAX_CHAT = 32           # more rows than this and the parser opens none
_REMOTE_TTL = 5.0        # seconds a remote discovery may be reused
_REMOTE_BUDGET = 6.0     # one remote, health through discovery, all of it
_HEALTH_BUDGET = 2.5     # a machine that hasn't said hello by now isn't answering
_CATALOG_FILE = ".machines.json"
_MACHINE_ICONS = ("node", "cpu", "network", "drive", "home", "atom")
_BODY_CAP = 32 << 20
_ADMIN_CAP = 1 << 20


class Refusal(Exception):
    """A configuration or request refusal, in words safe to show.

    Nothing here repeats a configured value. An error is exactly the text a
    reader pastes into a bug report, and one of these fields can be a key.
    """


def _bytes(text):
    return len(text.encode("utf-8", "replace"))


def valid_id(value):
    """An id the client accepts and a filename can hold.

    A leading dot is refused even though the parser would take one: the id
    becomes ``<id>.json`` in the providers directory, and onboarding
    shouldn't be able to write a hidden file or anything path-shaped. Ids
    made only of dots go the same way.
    """
    return (isinstance(value, str) and bool(_ID.fullmatch(value))
            and not value.startswith(".") and value.strip(".") != ""
            and value not in _RESERVED)


def is_loopback_host(host):
    host = (host or "").strip().strip("[]").lower()
    if host in ("localhost",):
        return True
    try:
        return ipaddress.ip_address(host).is_loopback
    except ValueError:
        return False


def _is_wildcard(host):
    try:
        return ipaddress.ip_address((host or "").strip("[]")).is_unspecified
    except ValueError:
        return host in ("", "*")


def _truncate_bytes(text, cap):
    """Cut a display name to the parser's byte limit, on a character edge."""
    if _bytes(text) <= cap:
        return text
    out = ""
    for char in text:
        if _bytes(out + char) > cap:
            break
        out += char
    return out.rstrip() or text[:1]


def _bare_host(value, port=True):
    if (not isinstance(value, str) or not value or _bytes(value) > 253
            or any(c in value for c in " /?#@\t\r\n")):
        return False
    if ":" not in value:
        return True
    if not port or value.count(":") != 1:
        return False
    host, number = value.rsplit(":", 1)
    return bool(host) and number.isdigit() and 1 <= int(number) <= 65535


def _http_url(value):
    return (isinstance(value, str)
            and (value.startswith("http://") or value.startswith("https://"))
            and not any(c.isspace() for c in value)
            and len(value) > value.find("://") + 3)


def _clean_url(value, field):
    """An API root Butterfly will dial itself.

    Plain http is allowed beyond loopback here, unlike in the client: a
    model server on the local network or a remote Butterfly across a private
    network is the whole point of this process, and the client only ever
    sees Butterfly's own address. Credentials, a query and a fragment stay
    refused, because a key pasted into an address rides every request and
    every log line a path reaches.
    """
    if not isinstance(value, str) or not value or _bytes(value) > 2048:
        raise Refusal('"%s" must be an http:// or https:// address' % field)
    if any(ord(c) <= 32 or c in '\\"<>' for c in value):
        raise Refusal('"%s" must be an http:// or https:// address' % field)
    parts = urllib.parse.urlsplit(value)
    try:
        port = parts.port
    except ValueError:
        port = -1
    if (parts.scheme not in ("http", "https") or not parts.hostname
            or parts.username or parts.password or parts.query
            or parts.fragment or port == -1 or (port is not None and not 1 <= port <= 65535)
            or "@" in parts.netloc):
        raise Refusal('"%s" must be an http:// or https:// address, with no '
                      'credentials, query or fragment in it' % field)
    return value.rstrip("/")


def _name(value, cap):
    if (not isinstance(value, str) or not value.strip()
            or _bytes(value) > cap
            or any(ord(c) < 32 or ord(c) == 127 for c in value)):
        raise Refusal('"name" must be a short name to put in the sidebar')
    return value


def _string(row, key, required=False):
    value = row.get(key)
    if value is None:
        if required:
            raise Refusal('"%s" is missing' % key)
        return None
    if not isinstance(value, str) or (required and not value):
        raise Refusal('"%s" must be a string%s' % (key, "" if not required else ", and not empty"))
    return value


# --- Provider validation -----------------------------------------------------
#
# One function judges a provider wherever it came from: a file in the
# providers directory, a legacy row somebody wrote years ago, or the Connect
# Service sheet. It returns the canonical dictionary, so what's written back
# to disk is the spelling Butterfly itself would have chosen.

def _validate_chat(row, kind):
    out = {}
    unknown = set(row) - _COMMON_KEYS - _CHAT_KEYS
    if unknown:
        raise Refusal("it has a key Butterfly doesn't know")
    base = row.get("base_url", row.get("url"))
    if "base_url" in row and "url" in row and row["base_url"] != row["url"]:
        raise Refusal('it names its address twice; keep "base_url"')
    if base is None:
        if kind != "muse":
            raise Refusal('"base_url" is missing')
        base = MUSE_BASE_URL
    out["base_url"] = _clean_url(base, "base_url")

    # An empty field from a form isn't a second spelling of anything.
    spellings = [k for k in ("api_key", "api_key_env", "api_key_file")
                 if row.get(k) not in (None, "")]
    if len(spellings) > 1:
        raise Refusal("it names a key more than once; keep one of "
                      '"api_key_env", "api_key_file" or "api_key"')
    for key in spellings:
        value = _string(row, key)
        if key == "api_key_env" and value and not _ENV_NAME.fullmatch(value):
            raise Refusal('"api_key_env" must name an environment variable')
        out[key] = value

    def model_id(value):
        return (isinstance(value, str) and bool(value) and _bytes(value) <= 256
                and all(ord(c) > 32 and ord(c) != 127 for c in value))

    if "models" in row:
        models = row["models"]
        if (not isinstance(models, list) or not 1 <= len(models) <= 128
                or not all(model_id(m) for m in models)
                or len(set(models)) != len(models)):
            raise Refusal('"models" must be an array of 1 to 128 model ids, '
                          "each named once")
        out["models"] = list(models)
    if "model" in row:
        model = _string(row, "model")
        if model and not model_id(model):
            raise Refusal('"model" must be one model id')
        if model:
            out["model"] = model
    if "model" not in out and "models" not in out:
        if kind != "muse":
            raise Refusal('it needs a "model", or "models" to take the first from')
        out["model"] = MUSE_MODEL

    host = urllib.parse.urlsplit(out["base_url"]).hostname or ""
    loopback = is_loopback_host(host)
    if "send_chat_id" in row:
        if not isinstance(row["send_chat_id"], bool):
            raise Refusal('"send_chat_id" must be true or false')
        send = row["send_chat_id"]
    else:
        # The bridge needs to know which chat a completion belongs to,
        # because the service behind it keeps conversations of its own.
        send = kind == "muse" and loopback
    if send and not loopback:
        # Butterfly's own address is loopback, so letting this through would
        # quietly defeat the client's rule rather than keep it. A hosted
        # server gets the history and the key, and nothing about how Hanabi
        # files the chat locally.
        raise Refusal('"send_chat_id" is only for a server on this machine')
    if send:
        out["send_chat_id"] = True
    return out


def _validate_remote(row):
    unknown = set(row) - _COMMON_KEYS - _REMOTE_KEYS
    if unknown:
        raise Refusal("it has a key Butterfly doesn't know")
    url = row.get("url", row.get("base_url"))
    if "url" in row and "base_url" in row and row["url"] != row["base_url"]:
        raise Refusal('it names its address twice; keep "url"')
    if url is None:
        raise Refusal('"url" is missing')
    out = {"url": _clean_url(url, "url")}
    spellings = [k for k in ("token", "token_env", "token_file")
                 if row.get(k) not in (None, "")]
    if len(spellings) > 1:
        raise Refusal("it names a token more than once; keep one spelling")
    for key in spellings:
        value = _string(row, key)
        if key == "token_env" and value and not _ENV_NAME.fullmatch(value):
            raise Refusal('"token_env" must name an environment variable')
        out[key] = value
    return out


def _validate_pelican(row):
    """Mirror the client's endpoint rules, field for field.

    The discovery document hands these rows straight to the client's parser,
    where one bad endpoint refuses the whole document. Judging them here is
    what keeps one provider's typo from costing the reader every other
    service they have.
    """
    out = {}
    kind = _string(row, "type") or ""
    if kind not in ("journal", "http"):
        # Older files used other spellings for the same two transports. The
        # fields settle it, the way the client settles it.
        journal = {"host", "mint_host", "verifier"} <= set(row)
        http = "base_url" in row
        if journal and not http:
            kind = "journal"
        elif http and not journal:
            kind = "http"
        else:
            raise Refusal('it doesn\'t describe a usable endpoint; set "type" '
                          'to "journal" with "host", "mint_host" and '
                          '"verifier", or to "http" with "base_url"')
    own = _HTTP_KEYS if kind == "http" else _SOCKET_KEYS
    if set(row) - _COMMON_KEYS - {"type", "web_base_url"} - own:
        raise Refusal("it has a key Butterfly doesn't know, or one that "
                      "belongs to the other transport")
    out["type"] = kind
    web = _string(row, "web_base_url")
    if web:
        if not _http_url(web):
            raise Refusal('"web_base_url" must be an http:// or https:// URL, or empty')
        out["web_base_url"] = web
    elif "web_base_url" in row:
        out["web_base_url"] = ""

    if kind == "http":
        base = _string(row, "base_url", required=True)
        if not _http_url(base):
            raise Refusal('"base_url" must be an http:// or https:// URL')
        out["base_url"] = base
        if "token" in row:
            out["token"] = _string(row, "token")
        return out

    for key in ("host", "mint_host", "verifier"):
        out[key] = _string(row, key, required=True)
    for key in ("app_id", "proxy_host", "web_origin", "web_verifier",
                "credential_kind", "credential_header", "auth_cookie",
                "csrf_header", "app_id_header", "app_id_state_header",
                "error_code_header", "mint_path", "file_image_path"):
        if key in row:
            out[key] = _string(row, key)
    for key, lo, hi in (("proxy_port", 1, 65535), ("validity_secs", 1, 2147483647)):
        if key in row:
            value = row[key]
            if not isinstance(value, int) or isinstance(value, bool) or not lo <= value <= hi:
                raise Refusal('"%s" must be a whole number between %d and %d' % (key, lo, hi))
            out[key] = value
    for key in ("host", "mint_host"):
        if not _bare_host(out[key]):
            raise Refusal('"%s" must be a bare host[:port], with no scheme or path' % key)
    if not _bare_host(out.get("proxy_host", "127.0.0.1"), port=False):
        raise Refusal('"proxy_host" must be a bare host; its port is "proxy_port"')
    origin = out.get("web_origin", "")
    if origin and not _bare_host(origin):
        raise Refusal('"web_origin" must be a bare host[:port], or empty')
    if bool(origin) != bool(out.get("web_verifier", "")):
        raise Refusal('"web_origin" and "web_verifier" go together, or neither does')
    for key in ("verifier", "web_verifier"):
        if any(c.isspace() for c in out.get(key, "")):
            raise Refusal('"%s" must not contain spaces' % key)
    app_id = out.get("app_id", "")
    if app_id and not (app_id.isdigit() and len(app_id) <= 20):
        raise Refusal('"app_id" must be digits only, at most 20, as a string')
    for key in ("credential_kind", "credential_header", "auth_cookie",
                "csrf_header", "app_id_header", "app_id_state_header",
                "error_code_header"):
        value = out.get(key, "")
        if value and not _WIRE_NAME.fullmatch(value):
            raise Refusal('"%s" may use letters, digits, dot, dash and '
                          "underscore, or be empty for the default" % key)
    mint = out.get("mint_path", "")
    if mint and not (len(mint) <= 512 and mint.startswith("/")
                     and not any(c in mint for c in " \t\r\n#")
                     and "{verifier}" in mint and "{validity}" in mint):
        raise Refusal('"mint_path" must be an absolute path carrying '
                      "{verifier} and {validity}, or empty for the default")
    for key in ("wire_names", "wire_aliases", "wire_prefixes", "wire_tokens",
                "wire_queries", "link_preview_urls"):
        if key not in row:
            continue
        value = row[key]
        if not isinstance(value, dict) or any(
                not n or _bytes(n) > 128 or not isinstance(v, str)
                or not v or _bytes(v) > 8192 for n, v in value.items()):
            raise Refusal('"%s" must map names to non-empty strings' % key)
        out[key] = dict(value)
    image = out.get("file_image_path", "")
    if image and not (image.startswith("/") and not any(c.isspace() for c in image)):
        raise Refusal('"file_image_path" must be an absolute path, or empty')
    return out


def validate_provider(row):
    """The canonical provider dictionary, or a Refusal saying why not."""
    if not isinstance(row, dict):
        raise Refusal("a provider must be an object")
    ident = row.get("id")
    if not valid_id(ident):
        raise Refusal('"id" may use letters, digits, dot, dash and '
                      "underscore, up to 64 characters, and it can't be "
                      "reserved or path-shaped")
    kind = row.get("kind")
    if kind not in KINDS:
        raise Refusal('"kind" must be one of ' + ", ".join(KINDS))
    # An endpoint's name gets 80 bytes in the client and a provider's 120,
    # so the cap follows where the name is going to land.
    name = _name(row.get("name"), 80 if kind == "pelican" else 120)
    if kind in CHAT_KINDS:
        body = _validate_chat(row, kind)
    elif kind == "butterfly_remote":
        body = _validate_remote(row)
    else:
        body = _validate_pelican(row)
    out = {"id": ident, "name": name, "kind": kind}
    out.update(body)
    return out


# --- Secrets -----------------------------------------------------------------

def _secret(row, plain, env, path):
    """A key or token read at request time, never held longer than a request.

    An unset environment variable means no key, not an error: the local Muse
    row has named one for years while the bridge holds its own sign-in. A key
    file that can't be read is different -- somebody pointed at it on
    purpose -- so that one says so, without naming the path.
    """
    if row.get(plain):
        return row[plain]
    if row.get(env):
        return os.environ.get(row[env], "")
    if row.get(path):
        try:
            with open(os.path.expanduser(row[path]), encoding="utf-8") as handle:
                return handle.read().strip("\r\n")
        except OSError:
            raise Refusal("its key file couldn't be read")
    return ""


def provider_key(row):
    return _secret(row, "api_key", "api_key_env", "api_key_file")


def remote_token(row):
    return _secret(row, "token", "token_env", "token_file")


class Redactor:
    """Cut known secrets out of a stream, including across chunk edges.

    A server that echoes a refused key back shouldn't get that key into the
    client, and a key split between two network chunks is still a key. Only
    a suffix that could grow into a secret is held back, so streaming stays
    streaming: a heartbeat isn't delayed waiting for words that may not come.
    """

    def __init__(self, secrets):
        forms = []
        for secret in secrets:
            if not secret:
                continue
            for form in (secret, urllib.parse.quote(secret, safe="")):
                raw = form.encode("utf-8", "replace")
                if raw and raw not in forms:
                    forms.append(raw)
        self.secrets = forms
        self.held = b""

    def feed(self, data, final=False):
        data = self.held + data
        self.held = b""
        for secret in self.secrets:
            data = data.replace(secret, b"[key]")
        if final or not self.secrets:
            return data
        keep = 0
        for secret in self.secrets:
            for size in range(min(len(secret) - 1, len(data)), 0, -1):
                if data.endswith(secret[:size]):
                    keep = max(keep, size)
                    break
        if keep:
            self.held, data = data[-keep:], data[:-keep]
        return data

    def text(self, value):
        out = value
        for secret in self.secrets:
            out = out.replace(secret.decode("utf-8", "replace"), "[key]")
        return out


# --- Configuration -----------------------------------------------------------

class Provider:
    __slots__ = ("row", "source", "detail")

    def __init__(self, row, source, detail=""):
        self.row, self.source, self.detail = row, source, detail

    @property
    def id(self):
        return self.row["id"]

    @property
    def kind(self):
        return self.row["kind"]


class Config:
    """One reading of the providers directory and the legacy file."""

    def __init__(self):
        self.providers = []          # usable, in display order
        self.problems = []           # service rows for files that didn't parse
        self.passthrough = {}        # legacy keys the client still owns
        self.default_endpoint = ""
        self.legacy_error = ""
        self.catalog = {}            # remote id -> saved name/icon/order
        self.this_machine = {}       # this machine's saved name and icon
        self.catalog_error = ""

    def by_id(self, ident):
        return next((p for p in self.providers if p.id == ident), None)


def _problem(ident, name, kind, source, detail):
    return {"id": ident, "name": name, "kind": kind, "source": source,
            "ok": False, "detail": detail}


def _legacy_chat(row):
    row = dict(row)
    kind = row.pop("kind", "openai_compat")
    if kind != "openai_compat":
        raise Refusal('it names a kind the client doesn\'t speak')
    # Muse's own row is the bridge make muse started. Everything else stays
    # an ordinary provider, and a row that never asked for a chat id doesn't
    # start sending one just because it moved behind Butterfly.
    row["kind"] = "muse" if row.get("id") == "muse" else "openai_compat"
    row.setdefault("send_chat_id", False)
    out = validate_provider(row)
    return out


def _legacy_endpoint(row):
    row = dict(row)
    row["kind"] = "pelican"
    return validate_provider(row)


def _read_legacy(path, config):
    """Fold .settings.json in, one row at a time.

    The client refuses a whole file over one bad endpoint. Butterfly doesn't
    have to: a typo from last year drops that row, says so in the service
    list, and leaves the providers directory working.
    """
    try:
        with open(path, encoding="utf-8") as handle:
            root = json.load(handle)
    except FileNotFoundError:
        return []
    except (OSError, ValueError):
        config.legacy_error = "the legacy settings file isn't readable JSON, so nothing came from it"
        return []
    if not isinstance(root, dict):
        config.legacy_error = "the legacy settings file isn't an object, so nothing came from it"
        return []

    if isinstance(root.get("layout_file"), str) and root["layout_file"]:
        config.passthrough["layout_file"] = root["layout_file"]
    for key in _APPEARANCE_KEYS:
        if key in root:
            # The look passes unjudged. The client drops a bad key on its own
            # and says so in its own words.
            config.passthrough[key] = root[key]
    if isinstance(root.get("web_panels"), list) and root["web_panels"]:
        config.passthrough["web_panels"] = root["web_panels"]
    stores = root.get("stores")
    if isinstance(stores, list) and stores:
        # A bad store refuses the client's whole document, endpoints
        # included, so stores are the one passthrough judged here. The rule
        # mirrors the client's: https, or http on this machine, no query or
        # credentials, one row per address.
        kept, seen = [], set()
        for row in stores[:32]:
            if not isinstance(row, dict) or set(row) - {"url", "token"}:
                continue
            url, token = row.get("url"), row.get("token", "")
            if not isinstance(token, str):
                continue
            try:
                clean = _clean_url(url, "url")
            except Refusal:
                continue
            parts = urllib.parse.urlsplit(clean)
            if parts.scheme != "https" and not is_loopback_host(parts.hostname or ""):
                continue
            if clean in seen:
                continue
            seen.add(clean)
            kept.append({"url": clean, **({"token": token} if "token" in row else {})})
        if kept:
            config.passthrough["stores"] = kept
    if isinstance(root.get("default_endpoint"), str):
        config.default_endpoint = root["default_endpoint"]

    providers = []
    for field, build in (("endpoints", _legacy_endpoint),
                         ("chat_providers", _legacy_chat)):
        rows = root.get(field)
        if not isinstance(rows, list):
            continue
        for index, row in enumerate(rows):
            where = "%s[%d]" % (field, index)
            try:
                providers.append(Provider(build(row), "legacy"))
            except Refusal as refusal:
                ident = row.get("id") if isinstance(row, dict) else ""
                ident = ident if isinstance(ident, str) and ident else where
                config.problems.append(_problem(
                    ident, ident, "pelican" if field == "endpoints" else "openai_compat",
                    "legacy", "%s: %s" % (where, refusal)))
    return providers


def _read_directory(directory, config):
    providers = []
    try:
        names = sorted(os.listdir(directory))
    except OSError:
        return providers
    for name in names:
        if not name.endswith(".json") or name.startswith("."):
            continue
        path = os.path.join(directory, name)
        if not os.path.isfile(path):
            continue
        try:
            with open(path, encoding="utf-8") as handle:
                row = json.load(handle)
        except (OSError, ValueError):
            config.problems.append(_problem(
                name[:-5], name[:-5], "", "providers_dir",
                "%s isn't readable JSON; that provider isn't open, and the rest still are" % name))
            continue
        try:
            providers.append(Provider(validate_provider(row), "providers_dir"))
        except Refusal as refusal:
            ident = row.get("id") if isinstance(row, dict) else ""
            ident = ident if isinstance(ident, str) and ident else name[:-5]
            kind = row.get("kind") if isinstance(row, dict) else ""
            config.problems.append(_problem(
                ident, ident, kind if kind in KINDS else "", "providers_dir",
                "%s: %s; that provider isn't open, and the rest still are" % (name, refusal)))
    return providers


def _machine_entry(row):
    """One saved catalog row, or None when it isn't one worth keeping."""
    if not isinstance(row, dict) or set(row) - {"name", "icon", "order"}:
        return None
    out = {}
    if "name" in row:
        try:
            out["name"] = _name(row["name"], 120)
        except Refusal:
            return None
    if "icon" in row:
        if row["icon"] not in _MACHINE_ICONS:
            return None
        out["icon"] = row["icon"]
    if "order" in row:
        order = row["order"]
        if isinstance(order, bool) or not isinstance(order, int) or not -999 <= order <= 999:
            return None
        out["order"] = order
    return out


def _read_catalog(directory, config):
    """The saved machine catalog beside the providers.

    Names, icons and order live in one small hidden file of their own
    rather than in the provider files, because renaming a machine should
    never rewrite the file that holds its token. This machine gets a row
    too, which a provider file couldn't give it: nobody configures the
    machine they're already on as a remote. A bad row drops alone, the way
    a bad provider does.
    """
    path = os.path.join(directory, _CATALOG_FILE)
    try:
        with open(path, encoding="utf-8") as handle:
            root = json.load(handle)
    except FileNotFoundError:
        return
    except (OSError, ValueError):
        config.catalog_error = ("the saved machine catalog isn't readable JSON, "
                                "so machines keep the names they came with")
        return
    if not isinstance(root, dict):
        config.catalog_error = ("the saved machine catalog isn't an object, "
                                "so machines keep the names they came with")
        return
    mine = _machine_entry(root.get("this_machine"))
    if mine:
        mine.pop("order", None)   # this machine stands first; there is no other place for it
        config.this_machine = mine
    rows = root.get("machines")
    for ident, row in (rows.items() if isinstance(rows, dict) else ()):
        entry = _machine_entry(row) if valid_id(ident) else None
        if entry:
            config.catalog[ident] = entry



def load_config(directory, settings_path):
    config = Config()
    _read_catalog(directory, config)
    directory_rows = _read_directory(directory, config)
    legacy_rows = _read_legacy(settings_path, config) if settings_path else []
    seen = {}
    # The providers directory wins on a shared id, whatever the kinds are.
    # A file dropped in the folder today is a newer decision than a row in a
    # settings file somebody may not have opened in months.
    for provider in directory_rows + legacy_rows:
        held = seen.get(provider.id)
        if held is not None:
            if provider.source == held.source:
                config.problems.append(_problem(
                    provider.id, provider.row["name"], provider.kind,
                    provider.source,
                    "another %s provider already uses this id, so this one isn't open"
                    % ("providers-folder" if provider.source == "providers_dir" else "legacy")))
            continue
        seen[provider.id] = provider
        config.providers.append(provider)
    # The catalog names the machines, so its name is the one the sidebar
    # section and every folded service carry too. Remote machines also take
    # the saved order, in the places remotes already held: a reader who put
    # the studio first didn't ask it to jump ahead of a local service.
    remotes = []
    for provider in config.providers:
        if provider.kind != "butterfly_remote":
            continue
        entry = config.catalog.get(provider.id, {})
        if entry.get("name"):
            provider.row = dict(provider.row, name=entry["name"])
        remotes.append(provider)
    ordered = sorted(remotes, key=lambda p: (
        config.catalog.get(p.id, {}).get("order", 0),
        remotes.index(p)))
    places = [i for i, p in enumerate(config.providers)
              if p.kind == "butterfly_remote"]
    for place, provider in zip(places, ordered):
        config.providers[place] = provider
    return config


def _fingerprint(directory, settings_path):
    """File times and sizes, enough to notice an edit without a watcher."""
    marks = []
    for path in [settings_path] if settings_path else []:
        try:
            stat = os.stat(path)
            marks.append((path, stat.st_mtime_ns, stat.st_size))
        except OSError:
            marks.append((path, None, None))
    try:
        names = sorted(os.listdir(directory))
    except OSError:
        names = []
    for name in names:
        if not name.endswith(".json"):
            continue
        try:
            stat = os.stat(os.path.join(directory, name))
            marks.append((name, stat.st_mtime_ns, stat.st_size))
        except OSError:
            marks.append((name, None, None))
    return tuple(marks)


# --- Talking to other servers ------------------------------------------------

def _connect(url, timeout):
    parts = urllib.parse.urlsplit(url)
    host = parts.hostname or ""
    port = parts.port or (443 if parts.scheme == "https" else 80)
    if parts.scheme == "https":
        return (http.client.HTTPSConnection(
            host, port, timeout=timeout, context=ssl.create_default_context()), parts)
    return http.client.HTTPConnection(host, port, timeout=timeout), parts


def http_exchange(method, url, headers=None, body=None, timeout=10, cap=8 << 20):
    """(status, headers, body) for a small request. Raises OSError freely."""
    connection, parts = _connect(url, timeout)
    try:
        target = parts.path or "/"
        if parts.query:
            target += "?" + parts.query
        connection.request(method, target, body=body, headers=headers or {})
        answer = connection.getresponse()
        return answer.status, answer.getheaders(), answer.read(cap + 1)[:cap]
    finally:
        connection.close()


class _ProbeFailure(Exception):
    """How a machine failed to answer, in a shape Settings can draw.

    The states stay apart because they ask different things of a reader.
    A refused connection means start Butterfly there, a timeout means the
    machine or the network between is gone, and an answer that isn't a
    Butterfly means something else holds that port. One red dot for all
    three would send somebody to check the wrong thing, so nothing here
    collapses them -- and nothing here repeats the saved address either,
    because a diagnosis is exactly the text a reader pastes somewhere.
    """

    def __init__(self, state, detail, phase="", status=None):
        super().__init__(detail)
        self.state, self.detail, self.phase = state, detail, phase
        self.status = status


def _probe_failure(error, phase):
    if isinstance(error, _ProbeFailure):
        return error
    if isinstance(error, socket.gaierror):
        return _ProbeFailure(
            "name_not_found",
            "the saved name didn't resolve, so nothing was dialled; check "
            "the spelling, and whether this network can see that machine",
            "resolve")
    if isinstance(error, ssl.SSLError):
        return _ProbeFailure(
            "tls",
            "the machine answered, but the TLS handshake didn't finish; "
            "the certificate or the name it was issued for is the place to look",
            "tls")
    if isinstance(error, (TimeoutError, socket.timeout)) or (
            isinstance(error, OSError) and error.errno == errno.ETIMEDOUT):
        if phase == "answer":
            return _ProbeFailure(
                "timed_out",
                "the machine accepted the connection and then said nothing "
                "in time; Butterfly there may be wedged, or something else "
                "is holding the port open", phase)
        return _ProbeFailure(
            "timed_out",
            "nothing answered in time, and nothing refused either; the "
            "machine is off, asleep, or on a network this one can't reach",
            phase or "connect")
    if isinstance(error, ConnectionRefusedError):
        return _ProbeFailure(
            "refused",
            "the machine refused the connection, so it's up but nothing "
            "is listening at the saved address; start Butterfly there, or "
            "check the port", "connect")
    if isinstance(error, OSError) and error.errno in (
            errno.EHOSTUNREACH, errno.ENETUNREACH, errno.EHOSTDOWN,
            errno.EACCES, errno.EPERM):
        return _ProbeFailure(
            "unreachable",
            "this network has no route to that machine, so the attempt "
            "never left; check the private network both machines share",
            "connect")
    if isinstance(error, (http.client.RemoteDisconnected,
                          ConnectionResetError, BrokenPipeError)):
        return _ProbeFailure(
            "closed",
            "the connection closed before an answer arrived; Butterfly "
            "there may have stopped mid-request", phase or "answer")
    if isinstance(error, http.client.HTTPException):
        return _ProbeFailure(
            "wrong_protocol",
            "something answered, but it didn't speak HTTP the way a "
            "Butterfly does; another program may hold that port", "answer")
    return _ProbeFailure(
        "unreachable", "the connection couldn't be made, and the system "
        "didn't say which of the usual reasons it was", phase or "connect")


def _traced_get(url, headers, deadline, cap):
    """One GET with its failure kept specific, phase by phase.

    http_exchange is enough when a caller only needs the answer. A
    diagnosis needs to know whether the name resolved, whether anything
    accepted, and whether what accepted ever spoke, so this walks the
    same road in the open. The trace id rides in the headers, which is how
    the machine on the other end can name this exact attempt later.
    """
    parts = urllib.parse.urlsplit(url)
    host = parts.hostname or ""
    port = parts.port or (443 if parts.scheme == "https" else 80)

    def left(phase):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise _probe_failure(TimeoutError(), phase)
        return remaining

    try:
        addresses = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
    except OSError as error:
        raise _probe_failure(error, "resolve")
    sock, last = None, None
    for family, kind, proto, _, address in addresses:
        candidate = socket.socket(family, kind, proto)
        try:
            candidate.settimeout(left("connect"))
            candidate.connect(address)
            sock = candidate
            break
        except OSError as error:
            last = _probe_failure(error, "connect")
            candidate.close()
            if time.monotonic() >= deadline:
                break
    if sock is None:
        raise last or _probe_failure(TimeoutError(), "connect")
    try:
        if parts.scheme == "https":
            sock.settimeout(left("tls"))
            sock = ssl.create_default_context().wrap_socket(
                sock, server_hostname=host)
        sock.settimeout(left("answer"))
        connection = http.client.HTTPConnection(host, port, timeout=left("answer"))
        connection.sock = sock
        try:
            target = parts.path or "/"
            if parts.query:
                target += "?" + parts.query
            connection.request("GET", target, headers=headers)
            answer = connection.getresponse()
            return answer.status, answer.getheaders(), answer.read(cap + 1)[:cap]
        finally:
            connection.close()
    except _ProbeFailure:
        raise
    except (OSError, http.client.HTTPException) as error:
        raise _probe_failure(error, "answer")


def _answer_failure(status, what="that machine"):
    if status in (401, 403):
        return _ProbeFailure(
            "unauthorized",
            "%s refused the token saved for it; the machine is fine, and "
            "the token on one side or the other is what changed" % what,
            "answer", status)
    return _ProbeFailure(
        "http_error",
        "%s answered HTTP %d instead of its services" % (what, status),
        "answer", status)


def _json_body(raw):
    try:
        out = json.loads(raw.decode("utf-8", "replace"))
    except ValueError:
        return None
    return out if isinstance(out, dict) else None


def _upstream_sentence(status, raw, redactor):
    """The server's own refusal, shortened and with any key cut out."""
    said = ""
    document = _json_body(raw)
    if document:
        error = document.get("error")
        if isinstance(error, dict):
            said = error.get("message") or ""
        elif isinstance(error, str):
            said = error
        said = said or document.get("detail") or document.get("message") or ""
    if not isinstance(said, str):
        said = ""
    said = " ".join(said.split())
    said = redactor.text(said)[:300]
    return "the server answered HTTP %d%s" % (status, ": " + said if said else "")


def _model_ids(raw):
    try:
        document = json.loads(raw.decode("utf-8", "replace"))
    except ValueError:
        return []
    rows = document if isinstance(document, list) else None
    if isinstance(document, dict):
        rows = document.get("data") or document.get("models")
    if not isinstance(rows, list):
        return []
    out = []
    for row in rows:
        ident = row if isinstance(row, str) else (
            row.get("id") or row.get("name") if isinstance(row, dict) else None)
        if isinstance(ident, str) and ident and ident not in out:
            out.append(ident)
    return out[:512]


# --- The pelican forward proxy -----------------------------------------------

class _ForwardProxy:
    """One TCP listener forwarding raw bytes to one upstream proxy.

    One listener per journal provider, because two providers may name two
    different upstream proxies and a byte stream carries nothing that says
    which one a connection meant. The first listener takes the stable port
    when it's free; the rest, and any listener that finds the port held,
    take an ephemeral one, and discovery reports the address that actually
    opened.
    """

    def __init__(self, host, wanted_port, upstream):
        self.upstream = upstream
        self._lock = threading.Lock()
        family = socket.AF_INET6 if ":" in host.strip("[]") else socket.AF_INET
        self.socket = socket.socket(family, socket.SOCK_STREAM)
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self.socket.bind((host.strip("[]"), wanted_port))
        except OSError:
            if not wanted_port:
                raise
            self.socket.bind((host.strip("[]"), 0))
        self.socket.listen(64)
        self.socket.settimeout(0.5)
        self.address = self.socket.getsockname()[:2]
        self._closed = threading.Event()
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def retarget(self, upstream):
        with self._lock:
            self.upstream = upstream

    def close(self):
        self._closed.set()
        with contextlib.suppress(OSError):
            self.socket.close()

    def _serve(self):
        while not self._closed.is_set():
            try:
                client, _ = self.socket.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            threading.Thread(target=self._carry, args=(client,), daemon=True).start()

    def _carry(self, client):
        with self._lock:
            host, port = self.upstream
        upstream = socket.socket(socket.AF_INET6 if ":" in host else socket.AF_INET,
                                 socket.SOCK_STREAM)
        try:
            upstream.settimeout(10)
            upstream.connect((host, port))
            upstream.settimeout(None)
            client.settimeout(None)
            for sock in (client, upstream):
                with contextlib.suppress(OSError):
                    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            peers = {client: upstream, upstream: client}
            while peers:
                ready, _, _ = select.select(list(peers), [], [], 60)
                if not ready:
                    continue
                for sock in ready:
                    if sock not in peers:
                        continue
                    try:
                        data = sock.recv(65536)
                    except OSError:
                        data = b""
                    other = peers[sock]
                    if not data:
                        # A half-close is information: the journal client
                        # shuts its writing side and still expects the reply.
                        with contextlib.suppress(OSError):
                            other.shutdown(socket.SHUT_WR)
                        del peers[sock]
                        continue
                    try:
                        other.sendall(data)
                    except OSError:
                        peers.clear()
                        break
        except OSError:
            pass
        finally:
            client.close()
            upstream.close()


# --- Butterfly ---------------------------------------------------------------

def parse_address(text, default_port=None):
    """``host:port``, ``[::1]:port`` or a bare port, as (host, port)."""
    text = (text or "").strip()
    if text.lower() == "none":
        return None
    if text.isdigit():
        return "127.0.0.1", int(text)
    if text.startswith("["):
        match = re.fullmatch(r"\[([^\]]+)\](?::(\d+))?", text)
        if not match:
            raise Refusal("an address looks like 127.0.0.1:18620 or [::1]:18620")
        return match.group(1), int(match.group(2) or default_port or 0)
    if ":" in text:
        host, _, port = text.rpartition(":")
        if not port.isdigit():
            raise Refusal("an address looks like 127.0.0.1:18620 or [::1]:18620")
        return host or "127.0.0.1", int(port)
    if default_port is None:
        raise Refusal("an address looks like 127.0.0.1:18620 or [::1]:18620")
    return text, default_port


def format_address(address):
    host, port = address
    return "[%s]:%d" % (host, port) if ":" in host else "%s:%d" % (host, port)


def _write_private(path, document):
    """One JSON file, private and whole or not at all."""
    folder = os.path.dirname(path)
    os.makedirs(folder, mode=0o700, exist_ok=True)
    handle, held_path = tempfile.mkstemp(dir=folder, prefix=".butterfly-",
                                         suffix=".tmp")
    try:
        os.fchmod(handle, 0o600)
        with os.fdopen(handle, "w", encoding="utf-8") as out:
            json.dump(document, out, indent=2, ensure_ascii=False)
            out.write("\n")
            out.flush()
            os.fsync(out.fileno())
        os.replace(held_path, path)
        os.chmod(path, 0o600)
    except BaseException:
        with contextlib.suppress(OSError):
            os.unlink(held_path)
        raise
    with contextlib.suppress(OSError):
        directory = os.open(folder, os.O_RDONLY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)

class Butterfly:
    def __init__(self, providers_dir, settings_path=None, name="",
                 listen=("127.0.0.1", 18620), socket_path=None,
                 proxy_listen=None, token="", allow_open=False):
        self.providers_dir = os.path.expanduser(providers_dir)
        self.settings_path = os.path.expanduser(settings_path) if settings_path else None
        self._given_name = name or socket.gethostname().split(".")[0] or "Butterfly"
        self.name = self._given_name
        self._started_at = time.time()
        self._traces = []             # recent attempts other machines named
        self.listen = listen
        self.socket_path = os.path.expanduser(socket_path) if socket_path else None
        self.token = token or ""
        self.allow_open = allow_open
        if proxy_listen is None:
            # The forward proxy follows the HTTP listener's host, so a
            # Butterfly reached across a private network offers a journal
            # proxy that network can also reach.
            host = listen[0] if listen else "127.0.0.1"
            proxy_listen = (host, DEFAULT_PROXY_PORT)
        if proxy_listen and ":" in proxy_listen[0].strip("[]"):
            # The client's proxy_host is a bare host with its port beside it,
            # so an IPv6 literal has nowhere to go in the document. Loopback
            # and wildcard have IPv4 spellings that mean the same listener;
            # a specific IPv6 address doesn't, and saying so beats handing
            # the client a document it refuses whole.
            host = proxy_listen[0].strip("[]")
            if is_loopback_host(host):
                proxy_listen = ("127.0.0.1", proxy_listen[1])
            elif _is_wildcard(host):
                proxy_listen = ("0.0.0.0", proxy_listen[1])
            else:
                raise Refusal("the pelican forward proxy needs an IPv4 address "
                              "or a name, because the client's proxy_host "
                              "can't hold an IPv6 literal")
        self.proxy_listen = proxy_listen
        self.warnings = []
        self.config = Config()
        self._fingerprint = None
        self._lock = threading.RLock()
        self._proxies = {}            # provider id -> _ForwardProxy
        self._proxy_problems = {}
        self._remotes = {}            # provider id -> (at, result)
        self._servers = []
        self.tcp_address = None
        self._started = False

    def process(self):
        return {"pid": os.getpid(),
                "uptime_seconds": max(0, int(time.time() - self._started_at))}

    def note_trace(self, trace, method, path):
        """Remember an attempt another machine named, briefly and plainly.

        A trace id is only useful if both ends can say it. The caller puts
        it beside its diagnosis; this end keeps the last few it was asked
        with, so `status` here can confirm the attempt really arrived.
        Routes only, never a query: a query can hold things a name shouldn't.
        """
        if not re.fullmatch(r"[A-Za-z0-9-]{4,40}", trace or ""):
            return
        with self._lock:
            self._traces.append({"trace_id": trace, "method": method,
                                 "path": path, "at": int(time.time())})
            del self._traces[:-20]

    # Lifecycle -------------------------------------------------------------

    def start(self):
        if self.listen and not is_loopback_host(self.listen[0]):
            if not self.token and not self.allow_open:
                raise Refusal(
                    "listening beyond this machine needs a token "
                    "(--token or HANABI_BUTTERFLY_TOKEN), because anyone who "
                    "can reach the port could otherwise spend your provider "
                    "keys and rewrite your services. --allow-open says the "
                    "network is trusted and starts anyway.")
            if not self.token:
                self.warnings.append(
                    "listening beyond this machine with no token; anyone who "
                    "can reach the port has your services")
        if self.proxy_listen and not is_loopback_host(self.proxy_listen[0]):
            self.warnings.append(
                "the pelican forward proxy listens beyond this machine and "
                "raw bytes can't carry a token, so keep that port on a "
                "network you trust")
        with contextlib.suppress(OSError):
            os.makedirs(self.providers_dir, mode=0o700, exist_ok=True)
        self.reload(force=True)
        if self.listen:
            server = _make_tcp_server(self, self.listen)
            self.tcp_address = server.server_address[:2]
            self._servers.append(server)
        if self.socket_path:
            try:
                self._servers.append(_make_unix_server(self, self.socket_path))
            except Refusal as refusal:
                # A second Butterfly on another port -- a proof, another
                # checkout -- finds the default socket held by the one
                # somebody's using all day. Losing the socket is a warning;
                # refusing to start would cost the launch its services.
                self.warnings.append(str(refusal) + ", so this instance serves TCP alone")
                self.socket_path = None
        # Half a second, the socketserver default: the interval only
        # bounds how long shutdown() waits, and at a tenth each of the
        # two listeners woke an idle daemon ten times a second forever.
        for server in self._servers:
            threading.Thread(target=server.serve_forever,
                             kwargs={"poll_interval": 0.5}, daemon=True).start()
        self._started = True
        return self

    def stop(self):
        for server in self._servers:
            with contextlib.suppress(Exception):
                server.shutdown()
                server.server_close()
        self._servers = []
        with self._lock:
            for proxy in self._proxies.values():
                proxy.close()
            self._proxies = {}
        if self.socket_path:
            with contextlib.suppress(OSError):
                os.unlink(self.socket_path)
        self._started = False

    @property
    def url(self):
        if not self.tcp_address:
            return ""
        return "http://" + format_address(self.tcp_address)

    def ready(self):
        with self._lock:
            proxies = {ident: format_address(proxy.address)
                       for ident, proxy in sorted(self._proxies.items())}
            providers = [p.id for p in self.config.providers]
        return {"ok": True, "ready": True, "version": VERSION, "name": self.name,
                "url": self.url or None,
                "listen": format_address(self.tcp_address) if self.tcp_address else None,
                "socket": self.socket_path,
                "proxy_listen": (format_address(self.proxy_listen)
                                 if self.proxy_listen else None),
                "proxies": proxies, "providers_dir": self.providers_dir,
                "settings": self.settings_path, "providers": providers}

    # Configuration ---------------------------------------------------------

    def reload(self, force=False):
        """Re-read the folder and the legacy file when either moved.

        Proxy listeners follow the configuration: a new journal provider
        gains one, a removed provider loses its listener, and a provider
        whose upstream changed keeps its port and retargets, so a client
        holding yesterday's discovery document still lands somewhere true.
        """
        mark = _fingerprint(self.providers_dir, self.settings_path)
        with self._lock:
            if not force and mark == self._fingerprint:
                return False
            self._fingerprint = mark
            self.config = load_config(self.providers_dir, self.settings_path)
            self.name = self.config.this_machine.get("name") or self._given_name
            self._remotes = {}
            wanted = {}
            if self.proxy_listen:
                for provider in self.config.providers:
                    row = provider.row
                    if provider.kind == "pelican" and row.get("type") == "journal":
                        wanted[provider.id] = (row.get("proxy_host", "127.0.0.1"),
                                               row.get("proxy_port", 10054))
            for ident in list(self._proxies):
                if ident not in wanted:
                    self._proxies.pop(ident).close()
                    self._proxy_problems.pop(ident, None)
            for ident, upstream in wanted.items():
                held = self._proxies.get(ident)
                if held is not None:
                    held.retarget(upstream)
                    continue
                try:
                    self._proxies[ident] = _ForwardProxy(
                        self.proxy_listen[0], self.proxy_listen[1], upstream)
                    self._proxy_problems.pop(ident, None)
                except OSError:
                    self._proxy_problems[ident] = (
                        "Butterfly couldn't open a forward-proxy listener for "
                        "it, so that endpoint isn't offered")
            return True

    # Federation ------------------------------------------------------------

    def _remote(self, provider):
        """One remote's own providers, cached briefly, one hop deep.

        The remote's service list says which providers are really its own.
        Only those fold in, which is what keeps a remote's remotes out
        without having to trust the shape of its discovery document.
        """
        now = time.monotonic()
        with self._lock:
            cached = self._remotes.get(provider.id)
            if cached and now - cached[0] < _REMOTE_TTL:
                return cached[1]
        row = provider.row
        trace = "bf-" + secrets.token_hex(4)
        # Both ends remember the attempt. This end made it, the studio
        # received it, and either status can name it afterwards.
        self.note_trace(trace, "GET", "/api/butterfly/health")
        started = time.monotonic()
        result = {"ok": False, "detail": "", "chat": [], "endpoints": [],
                  "problems": [], "name": row["name"], "trace_id": trace,
                  "state": "not_checked", "phase": "", "version": None,
                  "platform": "", "http_status": None, "latency_ms": 0,
                  "checked_at": int(time.time())}
        try:
            token = remote_token(row)
            headers = {"Accept": "application/json", "X-Hanabi-Trace": trace}
            if token:
                headers["Authorization"] = "Bearer " + token
            deadline = started + _REMOTE_BUDGET
            # Health first, on its own shorter clock. It's the probe: a
            # machine that hasn't said hello in a couple of seconds won't
            # be helped by asking it for discovery as well, and the answer
            # carries the version and kind the catalog draws.
            status, _, raw = _traced_get(
                row["url"] + "/api/butterfly/health", headers,
                min(deadline, started + _HEALTH_BUDGET), 64 << 10)
            if status != 200:
                raise _answer_failure(status)
            health = _json_body(raw)
            if (not health or health.get("ok") is not True
                    or not isinstance(health.get("version"), int)):
                raise _ProbeFailure(
                    "wrong_protocol",
                    "something answered with HTTP, but not like a Butterfly; "
                    "another program may hold that port", "answer", status)
            result["version"] = health["version"]
            if isinstance(health.get("platform"), str):
                result["platform"] = health["platform"][:32]
            if isinstance(health.get("name"), str) and health["name"]:
                result["name"] = health["name"][:120]
            documents = []
            for route, cap in (("/api/butterfly/providers", 2 << 20),
                               ("/api/butterfly/settings", 4 << 20)):
                status, _, raw = _traced_get(row["url"] + route, headers,
                                             deadline, cap)
                if status != 200:
                    raise _answer_failure(status)
                document = _json_body(raw)
                if document is None:
                    raise _ProbeFailure(
                        "wrong_protocol",
                        "that Butterfly answered health, then sent services "
                        "this one couldn't read as JSON", "answer", status)
                documents.append(document)
            self._fold_remote(provider, documents[0], documents[1], result)
            result["state"] = "ok"
        except _ProbeFailure as failure:
            result.update(state=failure.state, detail=failure.detail,
                          phase=failure.phase, http_status=failure.status)
        except Refusal as refusal:
            result.update(state="config", detail=str(refusal), phase="config")
        result["latency_ms"] = int(round((time.monotonic() - started) * 1000))
        result["checked_at"] = int(time.time())
        with self._lock:
            self._remotes[provider.id] = (time.monotonic(), result)
        return result

    def _fold_remote(self, provider, listing, settings, result):
        label = provider.row["name"]
        result["name"] = listing.get("name") if isinstance(listing.get("name"), str) else label
        rows = listing.get("providers")
        own, skipped = {}, 0
        for entry in rows if isinstance(rows, list) else []:
            if not isinstance(entry, dict) or not entry.get("ok"):
                continue
            if entry.get("kind") == "butterfly_remote" or str(entry.get("source", "")).startswith("remote:"):
                skipped += 1
                continue
            if isinstance(entry.get("id"), str):
                own[entry["id"]] = entry

        def folded_id(original):
            wanted = "%s--%s" % (provider.id, original)
            if len(wanted) <= 64:
                return wanted
            # The parser stops at 64 bytes. Keep as much of the readable
            # name as fits and let a short digest keep two long ids apart.
            digest = hashlib.sha256(wanted.encode()).hexdigest()[:8]
            return wanted[:55].rstrip(".-_") + "-" + digest

        endpoints = settings.get("endpoints")
        for row in endpoints if isinstance(endpoints, list) else []:
            if not isinstance(row, dict):
                continue
            entry = own.get(row.get("id"))
            if entry is None or entry.get("kind") != "pelican":
                continue
            if row.get("type") != "journal":
                skipped += 1   # an HTTP endpoint's token and auth origin stay home
                continue
            candidate = dict(row)
            candidate["id"] = folded_id(row["id"])
            candidate["name"] = _truncate_bytes(
                "%s · %s" % (label, row.get("name") or row["id"]), 80)
            candidate.pop("kind", None)
            try:
                # Judged again here, because a remote document is input like
                # any other and one bad endpoint refuses the client's whole
                # document, local services included.
                clean = validate_provider(dict(candidate, kind="pelican"))
            except Refusal:
                skipped += 1
                continue
            clean.pop("kind", None)
            if clean["id"] in {e["id"] for e in result["endpoints"]}:
                skipped += 1
                continue
            result["endpoints"].append(clean)

        chat = settings.get("chat_providers")
        for row in chat if isinstance(chat, list) else []:
            if not isinstance(row, dict):
                continue
            entry = own.get(row.get("id"))
            if entry is None or entry.get("kind") not in CHAT_KINDS:
                continue
            models = row.get("models") if isinstance(row.get("models"), list) else None
            model = row.get("model") if isinstance(row.get("model"), str) else ""
            probe = {"id": folded_id(row["id"]),
                     "name": _truncate_bytes(
                         "%s · %s" % (label, row.get("name") or row["id"]), 120),
                     "kind": "openai_compat", "base_url": "http://127.0.0.1/v1"}
            if models:
                probe["models"] = models
            if model:
                probe["model"] = model
            try:
                clean = validate_provider(probe)
            except Refusal:
                skipped += 1
                continue
            if clean["id"] in {c["id"] for c in result["chat"]}:
                skipped += 1
                continue
            result["chat"].append({
                "id": clean["id"], "name": clean["name"],
                "kind": entry["kind"], "original": row["id"],
                "remote": provider.id,
                "model": clean.get("model", ""), "models": clean.get("models", []),
                # The remote document can't say this when it was reached over
                # a network, but its service list can, and this machine may
                # be loopback to the client even when the studio isn't.
                "send_chat_id": bool(entry.get("send_chat_id"))})
        result["ok"] = True
        result["detail"] = "%d service(s) from %s" % (
            len(result["chat"]) + len(result["endpoints"]), result["name"] or label)
        if skipped:
            result["detail"] += ("; %d left out, because federation goes one "
                                 "hop and an HTTP endpoint stays on its own "
                                 "machine" % skipped)

    def _remotes_now(self, config):
        remotes = [p for p in config.providers if p.kind == "butterfly_remote"]
        if len(remotes) < 2:
            return {p.id: self._remote(p) for p in remotes}
        out, threads = {}, []
        for provider in remotes:
            thread = threading.Thread(
                target=lambda p=provider: out.__setitem__(p.id, self._remote(p)),
                daemon=True)
            thread.start()
            threads.append(thread)
        for thread in threads:
            thread.join(timeout=_REMOTE_BUDGET + 1)
        return out

    # The documents ---------------------------------------------------------

    def service_list(self, fetch_remotes=True):
        self.reload()
        with self._lock:
            config = self.config
            problems = list(config.problems)
            proxy_problems = dict(self._proxy_problems)
            proxies = dict(self._proxies)
        remotes = self._remotes_now(config) if fetch_remotes else {}
        providers = []
        for provider in config.providers:
            row, detail, ok = provider.row, "", True
            if provider.kind == "butterfly_remote":
                result = remotes.get(provider.id)
                if result is None:
                    detail = "not asked yet"
                else:
                    ok, detail = result["ok"], result["detail"]
            elif provider.id in proxy_problems:
                ok, detail = False, proxy_problems[provider.id]
            elif provider.kind == "pelican" and row.get("type") == "journal":
                proxy = proxies.get(provider.id)
                detail = ("journal traffic forwards through %s"
                          % format_address(proxy.address)) if proxy else ""
            elif provider.kind == "pelican":
                detail = ("an HTTP endpoint; it keeps pointing at its own "
                          "origin, where its auth routes live")
            entry = {"id": provider.id, "name": row["name"], "kind": provider.kind,
                     "source": provider.source, "ok": ok, "detail": detail}
            if provider.kind in CHAT_KINDS:
                entry["send_chat_id"] = bool(row.get("send_chat_id"))
            providers.append(entry)
            result = remotes.get(provider.id)
            if result and result["ok"]:
                for chat in result["chat"]:
                    providers.append({
                        "id": chat["id"], "name": chat["name"], "kind": chat["kind"],
                        "source": "remote:" + provider.id, "ok": True,
                        "detail": "through %s" % row["name"],
                        "send_chat_id": chat["send_chat_id"]})
                for endpoint in result["endpoints"]:
                    providers.append({
                        "id": endpoint["id"], "name": endpoint["name"],
                        "kind": "pelican", "source": "remote:" + provider.id,
                        "ok": True, "detail": "through %s" % row["name"]})
        providers.extend(problems)
        document = {"name": self.name, "version": VERSION,
                    "providers": providers, "providers_dir": self.providers_dir,
                    "settings": self.settings_path,
                    "machines": self._machines(config, remotes),
                    "process": self.process(), "traces": list(self._traces)}
        if config.catalog_error:
            document["catalog_error"] = config.catalog_error
        if config.legacy_error:
            document["detail"] = config.legacy_error
        return document

    def _machines(self, config, remotes):
        """Every machine Butterfly knows, this one first, none by address.

        The address and the token stay in this process, which is the whole
        reason the probe runs here: Settings can draw a dot, a reason and a
        trace id without ever holding where the studio lives.
        """
        mine = {"id": "", "this_machine": True, "name": self.name,
                "icon": config.this_machine.get("icon", "home"),
                "kind": "this_machine", "platform": sys.platform,
                "version": VERSION, "ok": True, "state": "ok", "phase": "",
                "detail": "Butterfly is running here.", "trace_id": "",
                "latency_ms": 0, "checked_at": int(time.time()),
                "http_status": None, "order": 0,
                "services": len([p for p in config.providers
                                 if p.kind != "butterfly_remote"]),
                "process": self.process()}
        out = [mine]
        for provider in config.providers:
            if provider.kind != "butterfly_remote":
                continue
            entry = config.catalog.get(provider.id, {})
            result = remotes.get(provider.id) or {}
            out.append({
                "id": provider.id, "this_machine": False,
                "name": provider.row["name"],
                "reported_name": result.get("name", ""),
                "icon": entry.get("icon", "node"),
                "kind": "butterfly_remote",
                "platform": result.get("platform", ""),
                "version": result.get("version"),
                "ok": bool(result.get("ok")),
                "state": result.get("state", "not_checked"),
                "phase": result.get("phase", ""),
                "detail": result.get("detail") or "not asked yet",
                "trace_id": result.get("trace_id", ""),
                "latency_ms": result.get("latency_ms", 0),
                "checked_at": result.get("checked_at", 0),
                "http_status": result.get("http_status"),
                "order": entry.get("order", 0),
                "services": len(result.get("chat", [])) + len(result.get("endpoints", []))})
        return out

    def status_document(self):
        document = self.service_list()
        machines = document["machines"]
        return {"ok": True,
                "machines_ok": all(m["ok"] for m in machines),
                "name": document["name"], "version": VERSION,
                "platform": sys.platform, "process": document["process"],
                "providers": len(document["providers"]),
                "machines": machines, "traces": document["traces"],
                **({"catalog_error": document["catalog_error"]}
                   if "catalog_error" in document else {})}

    def diagnose(self, ident=None):
        """Ask again, one machine or all of them, past the brief cache.

        This is what Retry presses and what `status` runs. A cached answer
        would make both of them theatre: the reader just started Butterfly
        on the studio, and the dot has to be about now.
        """
        self.reload()
        with self._lock:
            if ident:
                self._remotes.pop(ident, None)
            else:
                self._remotes = {}
        return self.status_document()

    def save_machine(self, row):
        """Rename or re-icon a machine, or move a remote one place.

        Only the catalog file changes. The provider file with the address
        and the token in it isn't opened for writing at all.
        """
        self.reload()
        with self._lock:
            config = self.config
            catalog = {k: dict(v) for k, v in config.catalog.items()}
            mine = dict(config.this_machine)
        remotes = [p.id for p in config.providers if p.kind == "butterfly_remote"]
        if row.get("move") in (-1, 1) and not isinstance(row.get("move"), bool):
            ident = row.get("id")
            if ident not in remotes:
                raise Refusal("that machine isn't a saved remote")
            at = remotes.index(ident)
            to = at + row["move"]
            if 0 <= to < len(remotes):
                remotes[at], remotes[to] = remotes[to], remotes[at]
            for order, other in enumerate(remotes):
                catalog.setdefault(other, {})["order"] = order
        else:
            if set(row) - {"id", "this_machine", "name", "icon"}:
                raise Refusal("a machine takes a name and an icon, nothing else")
            entry = {}
            if "name" in row:
                entry["name"] = _name(row["name"], 120)
            if "icon" in row:
                if row["icon"] not in _MACHINE_ICONS:
                    raise Refusal("that isn't an icon the catalog knows")
                entry["icon"] = row["icon"]
            if not entry:
                raise Refusal("there's nothing to save for that machine")
            if row.get("this_machine") is True:
                mine.update(entry)
            elif row.get("id") in remotes:
                catalog.setdefault(row["id"], {}).update(entry)
            else:
                raise Refusal("that machine isn't a saved remote")
        document = {"version": 1}
        if mine:
            document["this_machine"] = mine
        if catalog:
            document["machines"] = catalog
        _write_private(os.path.join(self.providers_dir, _CATALOG_FILE), document)
        self.reload(force=True)
        return document

    def settings_document(self, origin):
        """Exactly what the client's parser accepts, and nothing else."""
        self.reload()
        with self._lock:
            config = self.config
            proxies = dict(self._proxies)
            proxy_problems = dict(self._proxy_problems)
        remotes = self._remotes_now(config)
        origin_host = urllib.parse.urlsplit(origin).hostname or ""
        loopback_origin = is_loopback_host(origin_host)

        endpoints, chat = [], []
        held_ids = set()
        for provider in config.providers:
            row = provider.row
            if provider.kind == "pelican":
                if provider.id in proxy_problems:
                    continue
                endpoint = {k: v for k, v in row.items() if k != "kind"}
                proxy = proxies.get(provider.id)
                if proxy is not None:
                    host, port = proxy.address
                    if _is_wildcard(host):
                        # The client reached Butterfly under some name; that
                        # name is the one its journal dial can also reach.
                        host = origin_host or "127.0.0.1"
                    if ":" in host:
                        host = "127.0.0.1"
                    endpoint["proxy_host"], endpoint["proxy_port"] = host, port
                endpoints.append(endpoint)
                held_ids.add(provider.id)
            elif provider.kind in CHAT_KINDS:
                chat.append(self._chat_row(provider.id, row["name"], origin,
                                           loopback_origin,
                                           row.get("model", ""), row.get("models", []),
                                           bool(row.get("send_chat_id"))))
                held_ids.add(provider.id)
        # Local services first, so a local id always wins over a folded one
        # and the parser's 32-provider cap spends itself at home first.
        for provider in config.providers:
            result = remotes.get(provider.id)
            if not result or not result["ok"]:
                continue
            for row in result["chat"]:
                if row["id"] in held_ids:
                    continue
                held_ids.add(row["id"])
                chat.append(self._chat_row(row["id"], row["name"], origin,
                                           loopback_origin, row["model"],
                                           row["models"], row["send_chat_id"]))
            for endpoint in result["endpoints"]:
                if endpoint["id"] in held_ids:
                    continue
                held_ids.add(endpoint["id"])
                endpoints.append(endpoint)

        document = dict(config.passthrough)
        if endpoints:
            document["endpoints"] = endpoints
            ids = {e["id"] for e in endpoints}
            wanted = config.default_endpoint
            document["default_endpoint"] = (
                wanted if wanted in ids or wanted == "mock" else endpoints[0]["id"])
        if chat:
            document["chat_providers"] = chat[:_MAX_CHAT]
        return {k: document[k] for k in document if k in _TOP_KEYS}

    @staticmethod
    def _chat_row(ident, name, origin, loopback_origin, model, models, send):
        row = {"id": ident, "name": name, "kind": "openai_compat",
               "base_url": "%s/p/%s/v1" % (origin, urllib.parse.quote(ident, safe="._-"))}
        if model:
            row["model"] = model
        if models:
            row["models"] = list(models)
        if send and loopback_origin:
            row["send_chat_id"] = True
        return row

    def providers_document(self, fetch_remotes=True):
        document = self.service_list(fetch_remotes=fetch_remotes)
        document["ok"] = True
        return document

    # Proxy targets ---------------------------------------------------------

    def target(self, ident):
        """(kind, send_chat_id, url_for_suffix, secret) for a chat id."""
        self.reload()
        with self._lock:
            config = self.config
        provider = config.by_id(ident)
        if provider is not None and provider.kind in CHAT_KINDS:
            row = provider.row

            def local_url(suffix, row=row):
                if suffix.startswith("/v1/"):
                    return row["base_url"] + suffix[3:]
                root = row["base_url"][:-3] if row["base_url"].endswith("/v1") else row["base_url"]
                return root + suffix
            return provider.kind, bool(row.get("send_chat_id")), local_url, provider_key(row)
        if provider is not None:
            return None
        for remote in [p for p in config.providers if p.kind == "butterfly_remote"]:
            result = self._remote(remote)
            if not result["ok"]:
                continue
            for chat in result["chat"]:
                if chat["id"] != ident:
                    continue
                base = remote.row["url"] + "/p/" + urllib.parse.quote(
                    chat["original"], safe="._-")
                # Always through the remote Butterfly, never straight to the
                # service behind it: the key, the token and the redaction
                # all live on that machine. The chat id travels here because
                # this hop is the reader's own two Butterflies, which is the
                # one network crossing send_chat_id exists to survive.
                return (chat["kind"], chat["send_chat_id"],
                        lambda suffix, base=base: base + suffix,
                        remote_token(remote.row))
        return None

    def test_provider(self, row):
        try:
            clean = validate_provider(row)
        except Refusal as refusal:
            return {"ok": False, "detail": str(refusal), "models": []}
        kind = clean["kind"]
        try:
            if kind in CHAT_KINDS:
                key = provider_key(clean)
                redactor = Redactor([key, self.token])
                headers = {"Accept": "application/json"}
                if key:
                    headers["Authorization"] = "Bearer " + key
                status, _, raw = http_exchange(
                    "GET", clean["base_url"] + "/models", headers=headers, timeout=10)
                if status != 200:
                    return {"ok": False, "detail": _upstream_sentence(status, raw, redactor),
                            "models": []}
                models = [redactor.text(m) for m in _model_ids(raw)]
                return {"ok": True,
                        "detail": ("the server answered with %d model(s)" % len(models)
                                   if models else
                                   "the server answered, though it didn't list models"),
                        "models": models}
            if kind == "butterfly_remote":
                token = remote_token(clean)
                headers = {"Accept": "application/json"}
                if token:
                    headers["Authorization"] = "Bearer " + token
                trace = "bf-" + secrets.token_hex(4)
                headers["X-Hanabi-Trace"] = trace
                status, _, raw = _traced_get(
                    clean["url"] + "/api/butterfly/health", headers,
                    time.monotonic() + 10, 64 << 10)
                health = _json_body(raw) or {}
                if status != 200:
                    raise _answer_failure(status)
                if health.get("ok") is not True or not isinstance(health.get("version"), int):
                    return {"ok": False, "models": [],
                            "detail": "something answered with HTTP, but not "
                                      "like a Butterfly; another program may "
                                      "hold that port (trace %s)" % trace}
                name = health.get("name") if isinstance(health.get("name"), str) else "Butterfly"
                return {"ok": True,
                        "detail": "%s answered, with %s provider(s) of its own"
                                  % (name, health.get("providers", "?")),
                        "models": []}
            # Pelican: a TCP connect, and nothing sent. The journal protocol
            # opens with credentials this process doesn't hold, so reaching
            # the proxy is the honest thing a test can promise.
            if clean.get("type") == "journal":
                host = clean.get("proxy_host", "127.0.0.1")
                port = clean.get("proxy_port", 10054)
                what = "the upstream proxy accepted a connection"
            else:
                parts = urllib.parse.urlsplit(clean["base_url"])
                host = parts.hostname or ""
                port = parts.port or (443 if parts.scheme == "https" else 80)
                what = "the HTTP endpoint accepted a connection"
            with socket.create_connection((host, port), timeout=5):
                pass
            return {"ok": True, "detail": what, "models": []}
        except _ProbeFailure as failure:
            return {"ok": False, "detail": failure.detail, "models": [],
                    "state": failure.state}
        except Refusal as refusal:
            return {"ok": False, "detail": str(refusal), "models": []}
        except (OSError, http.client.HTTPException, ssl.SSLError) as error:
            failure = _probe_failure(error, "connect")
            return {"ok": False, "detail": failure.detail, "models": [],
                    "state": failure.state}

    def save_provider(self, row):
        """Onboarding's write: validated, private, and whole or not at all."""
        clean = validate_provider(row)
        os.makedirs(self.providers_dir, mode=0o700, exist_ok=True)
        path = os.path.join(self.providers_dir, clean["id"] + ".json")
        # A hand-named file already claiming this id would still be there
        # after the write, and which one won would come down to sorting.
        for name in sorted(os.listdir(self.providers_dir)):
            if not name.endswith(".json") or name == clean["id"] + ".json":
                continue
            try:
                with open(os.path.join(self.providers_dir, name), encoding="utf-8") as handle:
                    held = json.load(handle)
            except (OSError, ValueError):
                continue
            if isinstance(held, dict) and held.get("id") == clean["id"]:
                raise Refusal("%s in the providers folder already uses this id; "
                              "edit that file, or pick another id" % name)
        _write_private(path, clean)
        self.reload(force=True)
        return clean


# --- The one HTTP handler ----------------------------------------------------

_FORWARD_HEADERS = {"accept", "accept-language", "content-type", "user-agent",
                    "range", "if-none-match", "if-modified-since", "cache-control"}
_DROP_ANSWER = {"connection", "keep-alive", "transfer-encoding", "content-length",
                "te", "trailer", "upgrade", "proxy-authenticate",
                "proxy-authorization", "set-cookie"}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "Butterfly/1"

    def log_message(self, *args):
        # Nothing. A log line here could hold a path, a query or a sentence
        # from a server, and none of those belong in a file by default.
        pass

    def address_string(self):
        return "local"

    @property
    def butterfly(self):
        return self.server.butterfly

    # Answers ---------------------------------------------------------------

    def _send(self, status, raw, kind="application/json", extra=()):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        for key, value in extra:
            self.send_header(key, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(raw)

    def _json(self, status, document):
        self._send(status, json.dumps(document, ensure_ascii=False).encode(),
                   "application/json")

    def _refuse(self, status, detail):
        # Both spellings, because the client and the sheet each read one.
        self._json(status, {"ok": False, "error": detail, "detail": detail})

    def _api_refuse(self, status, detail):
        self._json(status, {"error": {"message": detail,
                                      "type": "invalid_request_error"}})

    # The request -----------------------------------------------------------

    def _origin(self):
        """Butterfly's address as this client reached it, or a Refusal."""
        butterfly = self.butterfly
        if getattr(self.server, "transport", "tcp") == "unix":
            address = butterfly.tcp_address or butterfly.listen or ("127.0.0.1", 18620)
            host, port = address
            if _is_wildcard(host):
                host = "127.0.0.1"
            return "http://" + format_address((host, port))
        authority = (self.headers.get("Host") or "").strip()
        if not authority:
            return butterfly.url
        try:
            host, port = parse_address(authority, default_port=butterfly.tcp_address[1])
        except Refusal:
            raise Refusal("the Host header isn't an address")
        if not host or any(c in host for c in " /?#@\\") or not 1 <= port <= 65535:
            raise Refusal("the Host header isn't an address")
        # A loopback listener answering to some other name is DNS rebinding,
        # and the discovery document would hand that name straight back as
        # the address of every provider.
        if is_loopback_host(butterfly.tcp_address[0]) and not is_loopback_host(host):
            raise Refusal("this Butterfly only answers to its own loopback address")
        return "http://" + format_address((host, port))

    def _body(self, cap):
        encoding = (self.headers.get("Transfer-Encoding") or "").lower()
        if "chunked" in encoding:
            out = b""
            while True:
                line = self.rfile.readline(8192)
                try:
                    size = int(line.split(b";")[0].strip() or b"0", 16)
                except ValueError:
                    raise Refusal("the request body wasn't framed correctly")
                if not size:
                    while self.rfile.readline(8192) not in (b"\r\n", b"\n", b""):
                        pass
                    return out
                if len(out) + size > cap:
                    raise Refusal("the request is too large")
                out += self.rfile.read(size)
                self.rfile.read(2)
        length = self.headers.get("Content-Length")
        if length is None:
            return b""
        try:
            length = int(length)
        except ValueError:
            raise Refusal("the request body wasn't framed correctly")
        if length < 0 or length > cap:
            raise Refusal("the request is too large")
        return self.rfile.read(length)

    def _json_request(self):
        raw = self._body(_ADMIN_CAP)
        if not raw:
            return {}
        try:
            out = json.loads(raw.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            raise Refusal("the request wasn't JSON")
        if not isinstance(out, dict):
            raise Refusal("the request must be a JSON object")
        return out

    def _authorized(self, path, origin):
        butterfly = self.butterfly
        page = self.headers.get("Origin")
        if page:
            # Butterfly answers Hanabi, not a web page somebody opened. The
            # one deliberate exception is a Space loading its own files from
            # Butterfly's own origin; it still can't spend a key, because
            # completions and the service routes refuse a page outright.
            spaces = re.fullmatch(r"/p/[^/]+/spaces(?:/.*)?", path)
            if not (spaces and self.command in ("GET", "HEAD") and page == origin):
                self._refuse(403, "Butterfly only answers Hanabi, not a web page")
                return False
        if butterfly.token:
            held = self.headers.get("Authorization") or ""
            wanted = "Bearer " + butterfly.token
            if not hmac.compare_digest(held, wanted):
                self._json(401, {"ok": False,
                                 "error": "Butterfly needs its bearer token",
                                 "detail": "Butterfly needs its bearer token"})
                return False
        return True

    # Proxying --------------------------------------------------------------

    def _proxy(self, ident, suffix, query):
        butterfly = self.butterfly
        try:
            found = butterfly.target(ident)
        except Refusal as refusal:
            self._api_refuse(502, "that provider can't be used: %s" % refusal)
            return
        if found is None:
            self._api_refuse(404, "Butterfly has no chat provider by that id")
            return
        kind, send_chat_id, url_for, secret = found
        if (suffix.startswith("/spaces") or suffix.startswith("/widgets/")
                or suffix in ("/health", "/refresh")) and kind != "muse":
            self._api_refuse(404, "only the Muse bridge serves that route")
            return
        try:
            body = self._body(_BODY_CAP) if self.command in ("POST", "PUT") else None
        except Refusal as refusal:
            self._api_refuse(413, str(refusal))
            return
        if suffix == "/v1/chat/completions" and body and not send_chat_id:
            # The client won't send a chat id it wasn't offered. Cutting it
            # here anyway means the promise doesn't rest on the client.
            try:
                document = json.loads(body)
                if isinstance(document, dict) and "hanabi_chat" in document:
                    del document["hanabi_chat"]
                    body = json.dumps(document).encode()
            except (ValueError, UnicodeDecodeError):
                pass
        headers = {}
        for key, value in self.headers.items():
            if key.lower() in _FORWARD_HEADERS:
                headers[key] = value
        # The client's Authorization is Butterfly's token, and its Origin is
        # Butterfly's address. Neither goes any further: the bridge refuses
        # a page's Origin on sight, and a hosted server has no business
        # holding the token that guards this machine's services.
        if secret:
            headers["Authorization"] = "Bearer " + secret
        url = url_for(suffix) + (("?" + query) if query else "")
        redactor = Redactor([secret, butterfly.token])
        try:
            connection, parts = _connect(url, timeout=600)
            connection.request(self.command,
                               (parts.path or "/") + (("?" + parts.query) if parts.query else ""),
                               body=body, headers=headers)
            answer = connection.getresponse()
        except (OSError, http.client.HTTPException, ssl.SSLError):
            self._api_refuse(502, "that provider didn't answer; check whether "
                                  "it's running")
            return
        try:
            self.send_response(answer.status)
            for key, value in answer.getheaders():
                if key.lower() in _DROP_ANSWER:
                    continue
                self.send_header(key, redactor.text(value))
            if not answer.getheader("Content-Type"):
                self.send_header("Content-Type", "application/json")
            self.send_header("X-Content-Type-Options", "nosniff")
            chunked = self.request_version != "HTTP/1.0"
            if chunked:
                self.send_header("Transfer-Encoding", "chunked")
            else:
                self.close_connection = True
            self.end_headers()

            def piece(data):
                self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n"
                                 if chunked else data)
                self.wfile.flush()
            if self.command == "HEAD":
                if chunked:
                    self.wfile.write(b"0\r\n\r\n")
                return
            while True:
                # read1 hands back what's there now. Reading to the end
                # would turn a streamed reply into a long silence followed
                # by the whole thing, which is the one failure a chat client
                # notices immediately.
                chunk = answer.read1(65536)
                if not chunk:
                    break
                out = redactor.feed(chunk)
                if out:
                    piece(out)
            tail = redactor.feed(b"", final=True)
            if tail:
                piece(tail)
            if chunked:
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
        except (OSError, http.client.HTTPException):
            # The client stopped, or the server went away mid-reply. Closing
            # is the truthful ending either way; the client keeps the words
            # that arrived and says the reply was cut short.
            self.close_connection = True
        finally:
            connection.close()

    # Routing ---------------------------------------------------------------

    def _route(self):
        butterfly = self.butterfly
        parts = urllib.parse.urlsplit(self.path)
        path = urllib.parse.unquote(parts.path)
        if len(path) > 1 and not path.startswith("/p/"):
            path = path.rstrip("/") or "/"
        try:
            origin = self._origin()
        except Refusal as refusal:
            self._refuse(403, str(refusal))
            return
        if not self._authorized(path, origin):
            with contextlib.suppress(Exception):
                self._body(_BODY_CAP)   # keep the connection usable
            return
        if path.startswith("/api/butterfly/"):
            butterfly.note_trace(self.headers.get("X-Hanabi-Trace") or "",
                                 self.command, path)

        match = re.fullmatch(
            r"/p/([^/]+)(/v1/models|/v1/chat/completions|/health|/refresh"
            r"|/spaces(?:/.*)?|/widgets/[^/]+/state)", path)
        if match:
            ident, suffix = match.groups()
            allowed = {"GET"} if suffix.endswith("/models") or suffix.startswith("/spaces") \
                or suffix == "/health" else \
                {"GET", "PUT"} if suffix.startswith("/widgets/") else {"POST"}
            if suffix.startswith("/spaces"):
                allowed = {"GET", "HEAD"}
            if self.command not in allowed:
                with contextlib.suppress(Exception):
                    self._body(_BODY_CAP)
                self._api_refuse(405, "that route doesn't take %s" % self.command)
                return
            # The path goes out re-encoded, so a Space name with a space in
            # it stays one name and a traversal stays text.
            suffix = urllib.parse.quote(suffix, safe="/@:_-.~!$&'()*+,;=%")
            self._proxy(ident, suffix, parts.query)
            return

        try:
            if path == "/api/butterfly/health" and self.command == "GET":
                butterfly.reload()
                with butterfly._lock:
                    count = len(butterfly.config.providers)
                self._json(200, {"ok": True, "version": VERSION,
                                 "name": butterfly.name, "providers": count,
                                 "platform": sys.platform,
                                 "process": butterfly.process()})
            elif path == "/api/butterfly/settings" and self.command == "GET":
                document = butterfly.settings_document(origin)
                query = urllib.parse.parse_qs(parts.query)
                if query.get("butterfly", [""])[0] in ("1", "true"):
                    document["butterfly"] = butterfly.service_list()
                self._json(200, document)
            elif path == "/api/butterfly/providers" and self.command == "GET":
                self._json(200, butterfly.providers_document())
            elif path == "/api/butterfly/providers" and self.command == "POST":
                row = self._json_request()
                try:
                    butterfly.save_provider(row)
                except Refusal as refusal:
                    self._refuse(400, str(refusal))
                    return
                self._json(200, butterfly.providers_document())
            elif path == "/api/butterfly/reload" and self.command == "POST":
                self._body(_ADMIN_CAP)
                butterfly.reload(force=True)
                self._json(200, butterfly.providers_document())
            elif path == "/api/butterfly/test" and self.command == "POST":
                self._json(200, butterfly.test_provider(self._json_request()))
            elif path == "/api/butterfly/status" and self.command == "GET":
                self._json(200, butterfly.status_document())
            elif path == "/api/butterfly/diagnose" and self.command == "POST":
                row = self._json_request()
                ident = row.get("id") if isinstance(row.get("id"), str) else None
                self._json(200, butterfly.diagnose(ident))
            elif path == "/api/butterfly/machines" and self.command == "POST":
                butterfly.save_machine(self._json_request())
                self._json(200, butterfly.providers_document(fetch_remotes=False))
            elif path.startswith("/api/butterfly/"):
                with contextlib.suppress(Exception):
                    self._body(_ADMIN_CAP)
                self._refuse(404, "Butterfly has no route there")
            else:
                with contextlib.suppress(Exception):
                    self._body(_ADMIN_CAP)
                self._refuse(404, "Butterfly has no route there")
        except Refusal as refusal:
            self._refuse(400, str(refusal))
        except OSError:
            with contextlib.suppress(OSError):
                self._refuse(500, "Butterfly couldn't finish that; check the "
                                  "providers folder's permissions")

    do_GET = _route
    do_POST = _route
    do_PUT = _route
    do_HEAD = _route
    do_DELETE = _route


def _make_tcp_server(butterfly, address):
    class Server(ThreadingHTTPServer):
        daemon_threads = True
        allow_reuse_address = True
        address_family = socket.AF_INET6 if ":" in address[0] else socket.AF_INET
    server = Server(address, Handler)
    server.butterfly, server.transport = butterfly, "tcp"
    return server


def _make_unix_server(butterfly, path):
    directory = os.path.dirname(path)
    if directory:
        os.makedirs(directory, mode=0o700, exist_ok=True)
    if os.path.exists(path):
        probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            probe.settimeout(1)
            probe.connect(path)
        except OSError:
            os.unlink(path)   # a socket nobody listens on is last run's leavings
        else:
            raise Refusal("another Butterfly is already listening on %s" % path)
        finally:
            probe.close()

    class Server(socketserver.ThreadingMixIn, socketserver.UnixStreamServer):
        daemon_threads = True
        allow_reuse_address = True
    try:
        server = Server(path, Handler)
    except OSError as error:
        raise Refusal("the Unix socket couldn't open (%s); socket paths have "
                      "a short length limit, so a path nearer your home "
                      "directory may be the fix" % error.strerror)
    os.chmod(path, 0o600)
    server.butterfly, server.transport = butterfly, "unix"
    return server


# --- The command line --------------------------------------------------------

def _default_providers_dir():
    return os.environ.get("HANABI_PROVIDERS_DIR") or "~/.config/hanabi/providers"


def _default_settings():
    held = os.environ.get("HANABI_SETTINGS_JSON")
    if held:
        return held
    local = os.path.join(os.getcwd(), ".settings.json")
    return local if os.path.isfile(local) else None


def _default_socket():
    return os.environ.get("HANABI_BUTTERFLY_SOCKET") or "~/.local/state/hanabi/butterfly.sock"


class _UnixConnection(http.client.HTTPConnection):
    def __init__(self, path, timeout=10):
        super().__init__("localhost", timeout=timeout)
        self._path = path

    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(self.timeout)
        self.sock.connect(self._path)


def client_request(options, method, path, body=None):
    """Ask a running Butterfly, over its socket when one's there."""
    headers = {"Accept": "application/json", "Content-Type": "application/json"}
    token = options.token
    if token:
        headers["Authorization"] = "Bearer " + token
    raw = json.dumps(body).encode() if body is not None else None
    failures = []
    if not options.url and options.socket and os.path.exists(options.socket):
        connection = _UnixConnection(options.socket)
        try:
            connection.request(method, path, body=raw, headers=headers)
            answer = connection.getresponse()
            return answer.status, answer.read()
        except OSError as error:
            failures.append(str(error))
        finally:
            connection.close()
    url = options.url or ("http://" + format_address(options.listen)
                          if options.listen else "http://127.0.0.1:18620")
    # A wildcard listener is reached through loopback, not through 0.0.0.0.
    parts = urllib.parse.urlsplit(url)
    if _is_wildcard(parts.hostname or ""):
        url = urllib.parse.urlunsplit(
            parts._replace(netloc="127.0.0.1:%d" % (parts.port or 18620)))
    status, _, raw_answer = http_exchange(method, url + path, headers=headers,
                                          body=raw, timeout=20)
    return status, raw_answer


def _parser():
    parser = argparse.ArgumentParser(
        prog="butterfly.py",
        description="Butterfly holds Hanabi's services and carries their traffic.")
    parser.add_argument("--listen", default=None,
                        help="TCP address, %s by default; \"none\" for the socket alone"
                             % DEFAULT_LISTEN)
    parser.add_argument("--socket", default=None,
                        help="Unix socket path, ~/.local/state/hanabi/butterfly.sock "
                             "by default; \"none\" disables it")
    parser.add_argument("--providers-dir", default=None)
    parser.add_argument("--settings", default=None,
                        help="legacy .settings.json to fold in; \"none\" skips it")
    parser.add_argument("--name", default=None)
    parser.add_argument("--token", default=None)
    parser.add_argument("--proxy-listen", default=None,
                        help="pelican forward-proxy address, the HTTP host on "
                             "port %d by default" % DEFAULT_PROXY_PORT)
    parser.add_argument("--allow-open", action="store_true",
                        help="listen beyond this machine without a token")
    parser.add_argument("--url", default=None,
                        help="the running Butterfly status and friends should ask")
    parser.add_argument("--json", action="store_true", dest="json",
                        help="status as JSON, for scripts; people get lines")
    return parser


def _print_status(document):
    process = document.get("process") or {}
    up = process.get("uptime_seconds", 0)
    print("Butterfly %s, version %s, pid %s, up %s" % (
        document.get("name", ""), document.get("version", "?"),
        process.get("pid", "?"),
        "%dh %dm" % (up // 3600, up % 3600 // 60) if up >= 3600
        else "%dm %ds" % (up // 60, up % 60) if up >= 60 else "%ds" % up))
    if document.get("catalog_error"):
        print("  " + document["catalog_error"])
    for machine in document.get("machines", []):
        facts = [machine.get("platform", ""),
                 "version %s" % machine["version"] if machine.get("version") is not None else "",
                 "%d service(s)" % machine.get("services", 0),
                 "%d ms" % machine["latency_ms"] if machine.get("latency_ms") else "",
                 "trace " + machine["trace_id"] if machine.get("trace_id") else ""]
        print("%-15s %-28s %s" % (
            machine.get("state", ""), machine.get("name", ""),
            ", ".join(f for f in facts if f)))
        if not machine.get("ok") and machine.get("detail"):
            print("                " + machine["detail"])


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    command = "start"
    if argv and argv[0] in ("start", "status", "reload", "providers"):
        command, argv = argv[0], argv[1:]
    options = _parser().parse_args(argv)
    try:
        options.listen = parse_address(options.listen or DEFAULT_LISTEN)
        proxy_listen = (parse_address(options.proxy_listen)
                        if options.proxy_listen else None)
    except Refusal as refusal:
        print("butterfly: %s" % refusal, file=sys.stderr)
        return 2
    socket_text = options.socket or _default_socket()
    options.socket = None if socket_text.lower() == "none" else os.path.expanduser(socket_text)
    options.token = options.token or os.environ.get("HANABI_BUTTERFLY_TOKEN", "")
    options.url = (options.url or os.environ.get("HANABI_BUTTERFLY_URL", "")).rstrip("/")
    if command == "start":
        options.url = ""
    providers_dir = options.providers_dir or _default_providers_dir()
    settings = options.settings
    if settings is None:
        settings = _default_settings()
    elif settings.lower() == "none":
        settings = None

    if command != "start":
        # Status asks again rather than reading a cache: somebody typing
        # it has usually just started the machine they're asking about.
        routes = {"status": ("POST", "/api/butterfly/diagnose", {}),
                  "reload": ("POST", "/api/butterfly/reload", {}),
                  "providers": ("GET", "/api/butterfly/providers", None)}
        method, path, body = routes[command]
        try:
            status, raw = client_request(options, method, path, body)
        except (OSError, http.client.HTTPException):
            if command != "providers" or options.url:
                print("butterfly: nothing answered; is Butterfly running?",
                      file=sys.stderr)
                return 2
            # The folder is still worth reading when nothing's running. The
            # answer says it's a local reading, so nobody mistakes a parsed
            # file for a service that answered.
            local = Butterfly(providers_dir, settings_path=settings,
                              name=options.name or "", listen=None,
                              proxy_listen=False)
            document = local.providers_document(fetch_remotes=False)
            document["running"] = False
            print(json.dumps(document, indent=2, ensure_ascii=False))
            return 0
        try:
            document = json.loads(raw)
        except ValueError:
            print("butterfly: the answer wasn't JSON", file=sys.stderr)
            return 2
        if command == "status" and status == 404:
            # A Butterfly started before this command knew about machines.
            # Health still answers whether it's there, so say that much and
            # name the ceiling instead of failing on a route it never had.
            try:
                status, raw = client_request(options, "GET", "/api/butterfly/health")
                document = json.loads(raw)
            except (OSError, http.client.HTTPException, ValueError):
                print("butterfly: nothing answered; is Butterfly running?",
                      file=sys.stderr)
                return 2
            document = dict(document, machines=[], machines_ok=True,
                            detail="the running Butterfly is older than this "
                                   "command, so it can't diagnose machines; "
                                   "restart it to get the whole answer")
        if command == "status" and not options.json:
            _print_status(document)
            if document.get("detail"):
                print("  " + document["detail"])
        else:
            print(json.dumps(document, indent=2, ensure_ascii=False))
        if status != 200:
            return 2
        # 1 for a Butterfly that's up with a machine that isn't, so a
        # script can tell degraded from gone.
        return 0 if document.get("machines_ok", True) else 1

    butterfly = Butterfly(
        providers_dir, settings_path=settings, name=options.name or "",
        listen=options.listen, socket_path=options.socket,
        proxy_listen=proxy_listen, token=options.token,
        allow_open=options.allow_open)
    try:
        butterfly.start()
    except (Refusal, OSError) as error:
        print("butterfly: %s" % error, file=sys.stderr)
        return 2
    for warning in butterfly.warnings:
        print("butterfly: WARNING: %s" % warning, file=sys.stderr, flush=True)
    # One JSON line, and only one, because scripts parse stdout.
    print(json.dumps(butterfly.ready(), ensure_ascii=False), flush=True)
    try:
        while True:
            time.sleep(3600)
    except KeyboardInterrupt:
        pass
    finally:
        butterfly.stop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
