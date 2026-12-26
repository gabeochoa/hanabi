#!/usr/bin/env python3
"""Muse chats in Hanabi, through a Chrome window the reader signed into.

Muse (https://muse.ai) publishes no chat API, so there's no server
Hanabi could point a provider row at. What there is, is the reader's own
signed-in page. This bridge sits between the two: it speaks the same
OpenAI-shaped completions API as any local model server on
http://127.0.0.1:18610/v1, and behind that it drives one dedicated Chrome
profile over the Chrome DevTools Protocol -- typing into the real composer,
pressing Enter, and reading the reply back out of the rendered page as it
arrives. The app itself doesn't change shape for any of this. Its chats are
ordinary provider chats in the sidebar and in native panes, and there's no
web view anywhere in Hanabi.

The trust boundaries are the point of the design, so they're worth naming:

  * The profile is Hanabi's own, ~/.config/hanabi/muse-profile, and the
    reader signs into it interactively, in a visible Chrome window, once.
    Nothing here reads, copies or even looks at the reader's everyday
    Chrome profile, and no cookie, token or password ever leaves the page.
    The bridge sees what the page renders and nothing else.
  * There's no stealth. Chrome runs as Chrome, with its ordinary flags and
    a debugging port on loopback, because this is the reader using their
    own account from their own computer.
  * The bridge listens on loopback, refuses requests that carry a web
    page's Origin, and never logs a prompt or a reply. Its state file holds
    thread addresses and chat names, not words.

The selectors and the streaming discipline -- only text that has stopped
changing goes out, so a reply Muse rewrites mid-flight can't duplicate in
an append-only stream -- follow the MIT-licensed Muse-Chat-MCP project
(https://github.com/duclm1x1/Muse-Chat-MCP), which proved the approach
against the live site. This implementation is Hanabi's own and uses only
Python's standard library, because `make muse-web` shouldn't need Node, npm or
a downloaded browser before it can open a window.

`make muse-web` (scripts/run_muse.py) owns this fallback's lifecycle. This file can also
run alone, which is how the tests drive it:

    python3 scripts/muse_bridge.py --serve
"""

import base64
import contextlib
import fcntl
import hashlib
import json
import os
import re
import secrets
import socket
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

SERVICE = "hanabi-muse-bridge"
MODEL = "muse-spark"

# What the page calls its own parts. These are the site's data attributes,
# not guesses about its styling, which is what gives them a chance of
# surviving a redesign.
COMPOSER = "[data-hatch-composer-root]"
EDITOR = ('[data-lexical-editor="true"], [data-hatch-composer-root] textarea, '
          '[data-hatch-composer-prehydration-input], '
          '[data-hatch-composer-root] [contenteditable="true"]')
STOP = '[data-testid="hatch-composer-stop-button"]'
ACTION_SLOT = "[data-hatch-composer-action-slot]"
MESSAGE = "[data-message-item]"
THREAD_ROW = '[data-testid="hatch-thread-row"]'
ERROR_NOTICE = '[data-testid="assistant-response-error-notice"]'
APPROVAL = ('[data-hatch-composer-approval-stack], '
            '[data-testid="hatch-inline-approval-card"]')


class BridgeError(Exception):
    """A sentence the reader can act on, never a stack trace."""


class ClientGone(Exception):
    """Hanabi stopped the reply or went away mid-stream."""


# --- Where things live -----------------------------------------------------


class Config:
    """Every path and port, with the defaults `make muse` promises.

    The environment can move them, which the tests use to run the whole
    loop against a fixture site in a scratch directory. A reader never has
    to set any of them.
    """

    def __init__(self, env=None):
        env = os.environ if env is None else env
        self.env = env
        self.site_url = env.get("HANABI_MUSE_SITE_URL") or "https://muse.ai/"
        if not self.site_url.endswith("/"):
            self.site_url += "/"
        self.cdp_port = int(env.get("HANABI_MUSE_CDP_PORT") or 9233)
        self.port = int(env.get("HANABI_MUSE_BRIDGE_PORT") or 18610)
        home = Path(env.get("HOME") or "~").expanduser()
        self.home = home
        self.config_dir = Path(env.get("HANABI_MUSE_CONFIG_DIR")
                               or home / ".config" / "hanabi")
        self.profile = Path(env.get("HANABI_MUSE_PROFILE")
                            or self.config_dir / "muse-profile")
        self.chrome = env.get("HANABI_MUSE_CHROME") or ""
        self.sync_limit = int(env.get("HANABI_MUSE_SYNC_LIMIT") or 30)
        self.reply_timeout = float(env.get("HANABI_MUSE_REPLY_TIMEOUT") or 600)
        parts = urllib.parse.urlparse(self.site_url)
        self.origin = "%s://%s" % (parts.scheme, parts.netloc)

    @property
    def base_url(self):
        return "http://127.0.0.1:%d/v1" % self.port

    @property
    def state_path(self):
        return self.config_dir / "muse-bridge-state.json"

    @property
    def lock_path(self):
        return self.config_dir / "muse-bridge.lock"

    @property
    def chrome_record(self):
        return self.config_dir / "muse-chrome.json"

    @property
    def signed_in_marker(self):
        return self.config_dir / "muse-signed-in"

    def store_dir(self):
        """Hanabi's provider store, the same answer the app gives."""
        named = self.env.get("HANABI_CHAT_PROVIDER_DIR")
        if named:
            return Path(named)
        if sys.platform == "darwin":
            return (self.home / "Library" / "Application Support" / "hanabi"
                    / "chat-providers")
        xdg = self.env.get("XDG_CONFIG_HOME")
        if xdg:
            return Path(xdg) / "hanabi" / "chat-providers"
        return self.home / ".config" / "hanabi" / "chat-providers"

    def same_site(self, url):
        return isinstance(url, str) and (
            url == self.origin or url.startswith(self.origin + "/"))


def thread_chat_id(url):
    """The local chat name for a thread address, stable across syncs.

    The root is the main chat and nothing else is. An address shape this
    code doesn't recognize still gets its own stable name from the whole
    address, because calling every unfamiliar thread "muse-main" would
    fold a sidebar full of conversations into one store file -- which
    looks exactly like finding them all and saving one.
    """
    parts = urllib.parse.urlparse(url)
    query = urllib.parse.parse_qs(parts.query)
    for key in ("thread", "chat", "conversation", "id"):
        if query.get(key):
            return _chat_name(query[key][0])
    held = parts.path + "#" + parts.fragment
    found = re.search(r"/(?:thread|chat|conversation|t)/([A-Za-z0-9._-]{3,120})",
                      held)
    if found and found.group(1) != "new":
        return _chat_name(found.group(1))
    found = re.search(
        r"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}",
        held, re.I)
    if found:
        return _chat_name(found.group(0))
    if parts.path in ("", "/") and not parts.query:
        return "muse-main"
    return "muse-" + hashlib.sha256(url.encode()).hexdigest()[:20]


def _chat_name(raw):
    clean = re.sub(r"[^A-Za-z0-9._-]", "-", raw).strip(".-") or "chat"
    return ("muse-" + clean)[:128]

# --- The Chrome DevTools Protocol, in the standard library ----------------
#
# Chrome hands out a WebSocket per page, and Python's standard library
# doesn't speak WebSocket as a client. The piece that's missing is small
# -- a handshake, masked frames out, whole or fragmented frames in -- and
# it's worth writing here rather than asking a fresh clone to install a
# package manager's worth of tooling to type into a text box.


class WebSocket:
    def __init__(self, url, timeout=30):
        parts = urllib.parse.urlparse(url)
        if parts.scheme != "ws":
            raise BridgeError("Chrome offered a debugging address this "
                              "bridge doesn't speak")
        self.sock = socket.create_connection(
            (parts.hostname, parts.port or 80), timeout=timeout)
        self.sock.settimeout(timeout)
        self.buffer = b""
        key = base64.b64encode(secrets.token_bytes(16)).decode()
        path = parts.path + ("?" + parts.query if parts.query else "")
        request = (
            "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n" % (path, parts.netloc, key))
        self.sock.sendall(request.encode())
        head = b""
        while b"\r\n\r\n" not in head:
            piece = self.sock.recv(4096)
            if not piece:
                raise BridgeError("Chrome closed the debugging connection")
            head += piece
        status, _, self.buffer = head.partition(b"\r\n\r\n")
        if b" 101" not in status.split(b"\r\n")[0]:
            raise BridgeError("Chrome refused the debugging connection")

    def close(self):
        with contextlib.suppress(OSError):
            self.sock.close()

    def _read(self, count):
        while len(self.buffer) < count:
            try:
                piece = self.sock.recv(max(65536, count - len(self.buffer)))
            except OSError:
                raise BridgeError("Chrome stopped answering on its "
                                  "debugging connection")
            if not piece:
                raise BridgeError("Chrome closed the debugging connection")
            self.buffer += piece
        out, self.buffer = self.buffer[:count], self.buffer[count:]
        return out

    def send(self, text):
        payload = text.encode()
        head = bytearray([0x81])
        mask = secrets.token_bytes(4)
        if len(payload) < 126:
            head.append(0x80 | len(payload))
        elif len(payload) < 65536:
            head.append(0x80 | 126)
            head += struct.pack("!H", len(payload))
        else:
            head.append(0x80 | 127)
            head += struct.pack("!Q", len(payload))
        head += mask
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        try:
            self.sock.sendall(bytes(head) + masked)
        except OSError:
            raise BridgeError("Chrome stopped answering on its debugging "
                              "connection")

    def receive(self):
        """One whole message, however Chrome chose to frame it."""
        message = b""
        while True:
            first, second = self._read(2)
            finished = bool(first & 0x80)
            opcode = first & 0x0F
            length = second & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._read(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._read(8))[0]
            mask = self._read(4) if second & 0x80 else None
            payload = self._read(length) if length else b""
            if mask:
                payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
            if opcode == 0x8:
                raise BridgeError("Chrome closed the debugging connection")
            if opcode in (0x9, 0xA):  # ping / pong
                continue
            message += payload
            if finished:
                return message.decode("utf-8", "replace")


class Page:
    """One page, spoken to over its own connection for one operation.

    The bridge connects afresh for each job rather than holding a socket
    open, so Chrome restarting, the reader closing a tab, or the bridge
    outliving a Hanabi session are all ordinary events instead of stale
    state to recover from.
    """

    def __init__(self, config, websocket):
        self.config = config
        self.ws = websocket
        self.serial = 0

    def close(self):
        self.ws.close()

    def call(self, method, **params):
        self.serial += 1
        wanted = self.serial
        self.ws.send(json.dumps({"id": wanted, "method": method,
                                 "params": params}))
        while True:
            answer = json.loads(self.ws.receive())
            if answer.get("id") != wanted:
                continue  # an event; this bridge polls instead of subscribing
            if "error" in answer:
                raise BridgeError("Chrome refused %s: %s" % (
                    method, answer["error"].get("message", "no reason given")))
            return answer.get("result") or {}

    def evaluate(self, expression):
        result = self.call("Runtime.evaluate", expression=expression,
                           returnByValue=True, awaitPromise=True)
        if result.get("exceptionDetails"):
            detail = result["exceptionDetails"]
            text = (detail.get("exception") or {}).get("description") or ""
            raise BridgeError("the Muse page refused a read: %s"
                              % (text.splitlines()[0] if text else "no reason"))
        return (result.get("result") or {}).get("value")

    def navigate(self, url):
        self.call("Page.navigate", url=url)

    def url(self):
        return self.evaluate("location.href") or ""


def cdp_json(config, path, method="GET", timeout=3):
    request = urllib.request.Request(
        "http://127.0.0.1:%d%s" % (config.cdp_port, path), method=method)
    with urllib.request.urlopen(request, timeout=timeout) as answer:
        return json.loads(answer.read().decode() or "null")


def cdp_up(config):
    try:
        return bool(cdp_json(config, "/json/version", timeout=1.5))
    except (OSError, ValueError, urllib.error.URLError):
        return False


def open_page(config):
    """The Muse tab in the dedicated Chrome, opened if there isn't one."""
    try:
        targets = cdp_json(config, "/json/list") or []
    except (OSError, ValueError, urllib.error.URLError):
        raise BridgeError("the Muse Chrome window isn't running; "
                          "`make muse` starts it")
    pages = [t for t in targets if t.get("type") == "page"
             and t.get("webSocketDebuggerUrl")]
    chosen = next((t for t in pages if config.same_site(t.get("url", ""))),
                  None)
    if chosen is None:
        try:
            chosen = cdp_json(config, "/json/new?" + urllib.parse.quote(
                config.site_url, safe=""), method="PUT", timeout=10)
        except (OSError, ValueError, urllib.error.URLError):
            chosen = pages[0] if pages else None
            if chosen is None:
                raise BridgeError("Chrome is running but wouldn't open a "
                                  "Muse tab")
    page = Page(config, WebSocket(chosen["webSocketDebuggerUrl"]))
    page.call("Page.enable")
    page.call("Runtime.enable")
    if not config.same_site(page.url()):
        page.navigate(config.site_url)
    return page


# --- Reading the page -------------------------------------------------------

# One read of everything the send loop needs, because polling four
# questions separately would let the answers disagree about the moment
# they describe.
SNAPSHOT = """(() => {
  const pick = (s) => document.querySelector(s);
  const all = (s) => [...document.querySelectorAll(s)];
  const editor = pick(%(editor)s);
  const root = pick(%(composer)s);
  const visible = (el) => !!el && el.getClientRects().length > 0;
  const error = pick(%(error)s);
  const hydration = pick('[data-hatch-shell-hydration-state]');
  let messages = all(%(message)s).map((el) => ({
    role: el.getAttribute('data-message-role') || '',
    text: el.innerText || '',
  }));
  if (!messages.length) {
    // A version of the page without message items still renders agent
    // bubbles and right-aligned user groups. Read those in document
    // order, because losing the main chat to a renamed attribute is
    // exactly the failure this fallback exists for.
    const agent = all('div[class*="hatch-agent-bubble-bg"]')
      .filter((e) => !e.closest('.ms-auto') && !e.closest('form'));
    const mine = all('.ms-auto')
      .filter((e) => !e.closest('form')
                     && !(e.parentElement && e.parentElement.closest('.ms-auto')));
    messages = [...agent.map((el) => [el, 'assistant']),
                ...mine.map((el) => [el, 'user'])]
      .sort((a, b) => (a[0].compareDocumentPosition(b[0]) & 2) ? 1 : -1)
      .map(([el, role]) => ({role, text: el.innerText || ''}));
  }
  return {
    url: location.href,
    composer: visible(editor),
    busy: !!root && root.getAttribute('aria-busy') === 'true',
    draft: !editor ? '' : (editor.tagName === 'TEXTAREA' || editor.tagName === 'INPUT'
             ? editor.value : (editor.innerText || '')),
    stop: all(%(stop)s).some(visible),
    approval: all(%(approval)s).some(visible),
    error: error ? (error.innerText || '').trim() : '',
    hydration: hydration
      ? hydration.getAttribute('data-hatch-shell-hydration-state') || '' : '',
    messages,
  };
})()""" % {"editor": json.dumps(EDITOR), "composer": json.dumps(COMPOSER),
          "error": json.dumps(ERROR_NOTICE), "stop": json.dumps(STOP),
          "approval": json.dumps(APPROVAL), "message": json.dumps(MESSAGE)}

# The chat list, in whichever shape the page is showing it. The live site
# keeps it behind a "Chats" button at ordinary window widths, so these rows
# often aren't in the document at all until that drawer opens -- a sync that
# only looked for a sidebar found a perfectly good account with no chats in
# it. Thread rows are the site's own name for them; links to a thread are
# the fallback if a redesign renames the row but keeps the route.
ROWS_JS = """const museVisible = (el) => !!el && el.getClientRects().length > 0
  && getComputedStyle(el).visibility !== 'hidden';
const museTitle = (el) => (el.innerText || '').split('\\n')
  .map((line) => line.replace(/\\s+/g, ' ').trim())
  .filter((line) => line && !/^more thread actions$/i.test(line))[0] || '';
const museRows = () => {
  let els = [...document.querySelectorAll(%s)].filter((el) => museTitle(el));
  if (!els.length) {
    const seen = new Set();
    els = [...document.querySelectorAll('a[href]')].filter((a) => {
      let path = '';
      try { path = new URL(a.href).pathname; } catch { return false; }
      if (!/^\\/thread\\/[^/]+\\/?$/.test(path) || /^\\/thread\\/new\\/?$/.test(path)
          || seen.has(path) || !museTitle(a)) return false;
      seen.add(path);
      return true;
    });
  }
  return els;
};
""" % json.dumps(THREAD_ROW)

THREADS = "(() => { " + ROWS_JS + """return museRows().map((el) => {
  const link = el.matches('a[href]') ? el : el.querySelector('a[href]');
  return {
    title: museTitle(el),
    href: link ? link.href : '',
    active: el.getAttribute('aria-current') === 'page'
            || el.getAttribute('aria-selected') === 'true',
  };
}); })()"""

# The centre of the control that opens the chat list, or null. An exact
# "Chats" label wins; the looser shapes are there for a rename, and "New
# chat" is never it, since opening a blank thread to look for old ones
# would be its own bug.
CHATS_BUTTON = "(() => { " + ROWS_JS + """
  const controls = [...document.querySelectorAll('button,[role=button],a')]
    .filter(museVisible);
  const label = (el) => ((el.getAttribute('aria-label') || '')
    || (el.innerText || '')).replace(/\\s+/g, ' ').trim();
  const wanted = controls.find((el) => /^chats$/i.test(label(el)))
    || controls.find((el) => /^(chat history|conversations|history)$/i.test(label(el)))
    || controls.find((el) => /chats|thread-list|chat-list/i.test(
         el.getAttribute('data-testid') || '')
         && !/new/i.test(label(el)));
  if (!wanted) return null;
  wanted.scrollIntoView({block: 'center'});
  const r = wanted.getBoundingClientRect();
  return {x: Math.round(r.x + r.width / 2), y: Math.round(r.y + r.height / 2)};
})()"""

ROLE_PREFIX = re.compile(r"^(You:|User message:|Assistant message:)\s*", re.I)


def clean_messages(rows):
    out = []
    for row in rows or []:
        role = row.get("role")
        if role not in ("user", "assistant"):
            continue
        text = ROLE_PREFIX.sub("", (row.get("text") or "").strip()).strip()
        if text:
            out.append({"role": role, "text": text})
    return out


class Browser:
    """The signed-in page, and the few things anyone asks of it."""

    def __init__(self, config, page=None):
        self.config = config
        self.page = page
        self.diagnostics = {}

    def __enter__(self):
        if self.page is None:
            self.page = open_page(self.config)
        return self

    def __exit__(self, *args):
        if self.page is not None:
            self.page.close()
            self.page = None

    def snapshot(self):
        try:
            return self.page.evaluate(SNAPSHOT) or {}
        except BridgeError:
            # A navigation can tear the context out from under a read.
            # That moment is a page that isn't ready, not a failure.
            return {}

    def signed_in(self):
        """The composer is the whole test, and it's a good one.

        Signed out, muse.ai is a landing page with a sign-in form and no
        composer at all -- checked against the live site in a throwaway
        profile before this was written. So nothing here needs to ask the
        site who the reader is, and nothing does.
        """
        return bool(self.snapshot().get("composer"))

    def wait_composer(self, timeout=90):
        deadline = time.monotonic() + timeout
        composer_since = None
        while time.monotonic() < deadline:
            shot = self.snapshot()
            if shot.get("composer") and not shot.get("busy"):
                hydration = shot.get("hydration") or ""
                if hydration in ("", "hydrated"):
                    return shot
                # Signing in redirects back to a shell that shows a
                # composer seconds before its data arrives, and reading
                # the page in that gap finds no chats on an account full
                # of them. The site's own hydration marker is the signal
                # to wait for; a marker stuck for half a minute isn't
                # worth stranding the launch over, though.
                if composer_since is None:
                    composer_since = time.monotonic()
                elif time.monotonic() - composer_since > 30:
                    return shot
            time.sleep(0.2)
        raise BridgeError("the Muse composer didn't become ready; the "
                          "Chrome window may still be signing in or loading")

    def goto(self, url, timeout=90):
        if not self.config.same_site(url):
            raise BridgeError("refusing to open an address that isn't Muse")
        if self.page.url() != url:
            self.page.navigate(url)
            time.sleep(0.3)
        self.wait_composer(timeout)
        # The composer can be ready while the transcript is still arriving,
        # and counting messages in that moment would make an old reply look
        # like the new one.
        return self.settled()

    def home(self):
        return self.goto(self.config.site_url)

    def settled(self, timeout=20, quiet=0.7):
        """Wait until the page stops changing under us, within reason."""
        deadline = time.monotonic() + timeout
        last, since = None, time.monotonic()
        shot = self.snapshot()
        while time.monotonic() < deadline:
            shot = self.snapshot()
            mark = (shot.get("url"), len(shot.get("messages") or []),
                    bool(shot.get("composer")))
            if mark != last:
                last, since = mark, time.monotonic()
            elif shot.get("composer") and time.monotonic() - since >= quiet:
                return shot
            time.sleep(0.15)
        return shot

    def _click_at(self, point):
        """A real mouse click, since dock controls can ignore synthetic ones."""
        if not isinstance(point, dict) or "x" not in point:
            return False
        for kind in ("mousePressed", "mouseReleased"):
            self.page.call("Input.dispatchMouseEvent", type=kind,
                           x=point["x"], y=point["y"], button="left",
                           clickCount=1)
        return True

    def _rows(self):
        try:
            return self.page.evaluate(THREADS) or []
        except BridgeError:
            return []

    def threads(self):
        """The chat list, opening the "Chats" drawer when it's collapsed.

        At ordinary widths the live page shows one conversation and a
        "Chats" button, and the rows don't exist until somebody presses
        it. This presses it the way a person would, then gives the list
        real time to populate, since the drawer can open empty while its
        data is still arriving.
        """
        shot = self.home()
        rows = self._rows()
        self.diagnostics = {
            "hydration": shot.get("hydration") or "no marker",
            "composer": bool(shot.get("composer")),
            "home_messages": len(clean_messages(shot.get("messages"))),
            "chats_button": False, "rows": len(rows),
        }
        if rows:
            return rows
        # The button itself can arrive after the composer does.
        point = None
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            rows = self._rows()
            if rows:
                self.diagnostics["rows"] = len(rows)
                return rows
            try:
                point = self.page.evaluate(CHATS_BUTTON)
            except BridgeError:
                point = None
            if point:
                break
            time.sleep(0.3)
        self.diagnostics["chats_button"] = bool(point)
        if not point:
            return []
        self._click_at(point)
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            rows = self._rows()
            if rows:
                # Let a list that's still filling in finish, rather than
                # importing however much of it arrived first.
                time.sleep(1.0)
                fuller = self._rows()
                rows = fuller if len(fuller) > len(rows) else rows
                self.diagnostics["rows"] = len(rows)
                return rows
            time.sleep(0.3)
        return []

    def open_row(self, index):
        # Going home closes the drawer, so every row starts by reopening it.
        self.threads()
        point = self.page.evaluate(
            "(() => { " + ROWS_JS
            + " const rows = museRows(); if (!rows[%d]) return null;"
              " rows[%d].scrollIntoView({block: 'center'});"
              " const r = rows[%d].getBoundingClientRect();"
              " return {x: Math.round(r.x + r.width / 2),"
              "         y: Math.round(r.y + r.height / 2)}; })()"
            % (index, index, index))
        before = self.snapshot()
        mark = (before.get("url"),
                json.dumps(before.get("messages") or []))
        if not self._click_at(point):
            return None
        # The old conversation keeps its composer through a soft
        # navigation, so "ready" can still mean the previous chat. Wait
        # for the address or the transcript to actually move before
        # believing anything on the page.
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            shot = self.snapshot()
            if (shot.get("url"),
                    json.dumps(shot.get("messages") or [])) != mark:
                break
            time.sleep(0.25)
        self.wait_composer()
        return self.settled()

    def new_chat(self):
        """A fresh side chat, through the app's own control or its route."""
        self.home()
        for attempt in range(2):
            point = self.page.evaluate(
                "(() => { " + ROWS_JS
                + " const wanted = [...document.querySelectorAll('button')]"
                  ".filter(museVisible)"
                  ".find((b) => /new side chat/i.test("
                  "(b.getAttribute('aria-label') || '') + ' ' + (b.innerText || '')));"
                  " if (!wanted) return null;"
                  " wanted.scrollIntoView({block: 'center'});"
                  " const r = wanted.getBoundingClientRect();"
                  " return {x: Math.round(r.x + r.width / 2),"
                  "         y: Math.round(r.y + r.height / 2)}; })()")
            if self._click_at(point):
                time.sleep(0.4)
                self.wait_composer()
                shot = self.settled()
                if shot.get("composer"):
                    return shot
            if attempt == 0:
                # The control can live inside the collapsed chat list.
                self.threads()
        # The route the page itself uses for a blank thread. This is a
        # better fallback than the home composer, which would quietly
        # continue the main chat instead of starting anything.
        try:
            return self.goto(self.config.site_url + "thread/new", timeout=30)
        except BridgeError:
            return self.home()

    def _focus_editor(self):
        return bool(self.page.evaluate(
            "(() => { const el = document.querySelector(%s); if (!el) return false;"
            " el.focus(); el.click(); el.focus();"
            " const s = window.getSelection();"
            " if (s && el.isContentEditable) { s.selectAllChildren(el);"
            " s.collapseToEnd(); } return true; })()" % json.dumps(EDITOR)))

    def _press_enter(self):
        for kind in ("keyDown", "keyUp"):
            self.page.call("Input.dispatchKeyEvent", type=kind, key="Enter",
                           code="Enter", windowsVirtualKeyCode=13,
                           nativeVirtualKeyCode=13,
                           text="\r" if kind == "keyDown" else "")

    def stop_reply(self):
        with contextlib.suppress(Exception):
            self.page.evaluate(
                "(() => { const b = document.querySelector(%s);"
                " if (b) b.click(); return !!b; })()" % json.dumps(STOP))

    def send(self, prompt, on_text, tick=lambda: None):
        """Type one prompt, then stream the rendered reply as it settles.

        `on_text` hears the whole reply so far each time a longer piece of
        it has stopped changing. `tick` runs on every poll, which is how
        the HTTP side keeps the stream warm and notices Hanabi hanging up.
        """
        emit = on_text
        def on_text(whole):
            try:
                emit(whole)
            except ClientGone:
                self.stop_reply()
                raise
        shot = self.wait_composer()
        if (shot.get("draft") or "").strip():
            raise BridgeError("the Muse Chrome window is holding an unsent "
                              "draft, so Hanabi didn't type over it; send or "
                              "clear it there and try again")
        before = clean_messages(shot.get("messages"))
        assistants_before = sum(1 for m in before if m["role"] == "assistant")
        error_before = shot.get("error") or ""

        if not self._focus_editor():
            raise BridgeError("the Muse composer wouldn't take focus")
        self.page.call("Input.insertText", text=prompt)
        time.sleep(0.15)
        if not (self.snapshot().get("draft") or "").strip():
            # Some editors ignore inserted text until they hear the editing
            # command their own keyboard handling sends.
            self._focus_editor()
            self.page.evaluate("document.execCommand('insertText', false, %s)"
                               % json.dumps(prompt))
            time.sleep(0.15)
        if not (self.snapshot().get("draft") or "").strip():
            raise BridgeError("the Muse composer didn't accept the message")

        self._press_enter()
        sent = False
        for _ in range(12):
            time.sleep(0.3)
            shot = self.snapshot()
            if shot.get("stop") or not (shot.get("draft") or "").strip():
                sent = True
                break
        if not sent:
            self.page.evaluate(
                "(() => { const slot = document.querySelector(%s);"
                " const buttons = slot ? [...slot.querySelectorAll('button')] : [];"
                " const last = buttons[buttons.length - 1];"
                " if (last) last.click(); return !!last; })()"
                % json.dumps(ACTION_SLOT))

        deadline = time.monotonic() + self.config.reply_timeout
        seen_stop = False
        last, committed, stable_since = "", "", time.monotonic()
        url = shot.get("url") or self.config.site_url
        note = ""
        while time.monotonic() < deadline:
            try:
                tick()
            except ClientGone:
                # Stop in Hanabi should stop the work, not just the
                # listening. The page's own stop button is right there.
                self.stop_reply()
                raise
            shot = self.snapshot()
            url = shot.get("url") or url
            if shot.get("stop"):
                seen_stop = True
            replies = [m["text"] for m in clean_messages(shot.get("messages"))
                       if m["role"] == "assistant"]
            text = replies[-1].strip() if len(replies) > assistants_before else ""
            if text != last:
                last, stable_since = text, time.monotonic()
            idle = time.monotonic() - stable_since
            # Only stable, growing text goes out. Muse can rewrite a draft
            # while it works, and an append-only stream can't take words
            # back.
            if (text and text != committed and text.startswith(committed)
                    and idle >= 0.6):
                committed = text
                on_text(committed)
            error = shot.get("error") or ""
            if error and error != error_before and not text:
                raise BridgeError(error[:500])
            if shot.get("approval") and idle > 2 and not shot.get("stop"):
                note = ("\n\nMuse is waiting for an approval in its Chrome "
                        "window. Answer it there, then send another message "
                        "here.")
                break
            if text and not shot.get("stop") and idle > (1.2 if seen_stop else 2.5):
                break
            time.sleep(0.25)
        else:
            if not last:
                raise BridgeError("Muse didn't answer within %d minutes"
                                  % max(1, int(self.config.reply_timeout // 60)))
            note = ("\n\nThe reply was still arriving when Hanabi stopped "
                    "waiting, so this may not be all of it.")
        if not last and not note:
            raise BridgeError("Muse finished without a reply Hanabi could read")
        reply = (last + note).strip() if last else note.strip()
        if reply != committed and reply.startswith(committed):
            on_text(reply)
            committed = reply
        # A reply Muse rewrote into something else entirely can't be
        # un-sent, so Hanabi keeps what it already showed rather than
        # stitching two drafts together.
        return committed or reply, url


# --- Which conversation a completion belongs to ----------------------------
#
# The completions API doesn't hold a conversation, so Hanabi sends the
# whole history every time. Muse does hold one. The state file is the
# join between them: a local chat name and the thread address it lives at,
# recorded when the bridge creates a thread and seeded when a sync imports
# one. Hanabi only names its chat to a loopback bridge that asked
# ("send_chat_id"), so this never reaches a hosted server.


def load_state(config):
    try:
        state = json.loads(config.state_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        state = {}
    if not isinstance(state, dict) or not isinstance(state.get("threads"), dict):
        state = {"version": 1, "threads": {}}
    return state


def save_state(config, state):
    config.config_dir.mkdir(parents=True, exist_ok=True)
    threads = state.get("threads") or {}
    if len(threads) > 1000:
        state["threads"] = dict(list(threads.items())[-1000:])
    held = config.state_path.with_suffix(".held-%d" % os.getpid())
    held.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")
    os.chmod(held, 0o600)
    os.replace(held, config.state_path)


@contextlib.contextmanager
def browser_lock(config):
    """One window, one job at a time, across processes.

    A sync navigating the page while a reply is streaming into it would
    lose that reply, and the two run in different processes, so the lock
    has to be a file rather than a thread's.
    """
    config.config_dir.mkdir(parents=True, exist_ok=True)
    handle = open(config.lock_path, "a+")
    try:
        fcntl.flock(handle, fcntl.LOCK_EX)
        yield
    finally:
        fcntl.flock(handle, fcntl.LOCK_UN)
        handle.close()


def words_of(content):
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        return "\n".join(part.get("text", "") for part in content
                         if isinstance(part, dict)
                         and isinstance(part.get("text"), str))
    return ""


def plan_turn(body, state):
    """(chat, thread address or None for a new chat, the words to type).

    A known chat types only its newest message, because Muse already
    holds the rest. An unknown one with history -- a fork, or a chat from
    before this bridge existed -- carries that history into a fresh side
    chat in plain words, once, and is known from then on.
    """
    messages = body.get("messages")
    if not isinstance(messages, list) or not messages:
        raise BridgeError("the request held no messages")
    chat = body.get("hanabi_chat")
    if chat is not None and not (isinstance(chat, str)
                                 and re.fullmatch(r"[A-Za-z0-9._-]{1,128}", chat)):
        raise BridgeError("the request named its chat in a shape Hanabi "
                          "doesn't write")
    system = [words_of(m.get("content")) for m in messages
              if isinstance(m, dict) and m.get("role") == "system"]
    turns = [{"role": m["role"], "text": words_of(m.get("content"))}
             for m in messages if isinstance(m, dict)
             and m.get("role") in ("user", "assistant")
             and words_of(m.get("content")).strip()]
    if not turns or turns[-1]["role"] != "user":
        raise BridgeError("the request didn't end with a message to send")
    prompt = turns[-1]["text"]
    known = (state.get("threads") or {}).get(chat) if chat else None
    if known:
        return chat, known, prompt
    earlier = turns[:-1]
    if earlier:
        said = "\n\n".join(
            ("I said:\n" if turn["role"] == "user" else "You said:\n")
            + turn["text"] for turn in earlier)
        prompt = ("I'm continuing a conversation I started in another app. "
                  "Here's what we said, in order:\n\n%s\n\nMy next message "
                  "is:\n\n%s" % (said, prompt))
    if any(system):
        prompt = "\n\n".join([s for s in system if s] + [prompt])
    return chat, None, prompt


# --- Importing the sidebar --------------------------------------------------
#
# Existing chats become ordinary files in Hanabi's provider store, which
# is what makes them native rather than a second kind of thing: the
# sidebar, tabs, splits, search and the composer all already know what a
# store file is. The rules that matter are about not losing words. A local
# chat that's longer than the site's copy is holding a message Muse
# hasn't heard yet, so it stands. One the same length stands too, because
# Hanabi kept the reader's own formatting and the rendered page didn't.


def merge_chat(held, title, messages, now=None):
    now = int(time.time()) if now is None else now
    if held is None:
        held = {"version": 1, "provider": "muse", "title": "",
                "title_is_human": False, "model": MODEL,
                "created_at": now, "updated_at": now, "archived": False,
                "messages": []}
    local = [m for m in held.get("messages") or []
             if m.get("text") or m.get("role") == "user"]
    changed = False
    if len(messages) > len(local):
        held["messages"] = [
            {"id": i + 1, "role": m["role"], "text": m["text"],
             "created_at": now, "local_id": "", "complete": True}
            for i, m in enumerate(messages)]
        held["updated_at"] = now
        changed = True
    if title and not held.get("title_is_human") and held.get("title") != title:
        held["title"] = title
        changed = True
    held["next_seq"] = max([m.get("id", 0) for m in held["messages"]] + [0]) + 1
    last = next((m["text"] for m in reversed(held["messages"])
                 if m.get("text")), "")
    held["preview"] = re.sub(r"\s+", " ", last).strip()[:160]
    return held, changed


def write_chat(config, chat, document):
    directory = config.store_dir() / "muse"
    directory.mkdir(parents=True, exist_ok=True)
    os.chmod(directory, 0o700)
    document = dict(document, chat=chat, provider="muse", version=1)
    held = directory / (".held-%d-%s" % (os.getpid(), chat))
    held.write_text(json.dumps(document, ensure_ascii=False, indent=2) + "\n",
                    encoding="utf-8")
    os.chmod(held, 0o600)
    os.replace(held, directory / (chat + ".json"))


def readable_chats(config):
    """Store files Hanabi will actually show, judged the way the app judges.

    The app drops a file it can't read without saying so, so counting
    writes isn't evidence anybody will see a chat. This reads the store
    back with the app's own rules: the name matches the file, every
    message carries a numeric id and a role the transcript knows.
    """
    directory = config.store_dir() / "muse"
    out = set()
    if not directory.is_dir():
        return out
    for path in directory.glob("*.json"):
        try:
            held = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if (not isinstance(held, dict) or held.get("chat") != path.stem
                or not re.fullmatch(r"[A-Za-z0-9._-]{1,128}", path.stem)
                or not isinstance(held.get("messages"), list)
                or any(not isinstance(m, dict)
                       or not isinstance(m.get("id"), int) or m["id"] <= 0
                       or isinstance(m.get("id"), bool)
                       or m.get("role") not in ("user", "assistant")
                       or not isinstance(m.get("text"), str)
                       for m in held["messages"])):
            continue
        out.add(path.stem)
    return out


def sync(config, say=lambda text: None):
    """Bring the chats home. Returns (chats in the store, chats that changed).

    The conversation the home page is already showing comes first and
    doesn't depend on any list. Then every row in the list gets a store
    file, full stop: one whose transcript loads gets its words, and one
    that won't open or won't fill in yet gets its title and its thread
    address, so it stands in the sidebar and the next launch can finish
    the job. A row the reader can see on muse.ai shouldn't be missing
    from Hanabi because its transcript was slow.
    """
    stored, changed_count = set(), 0
    diagnostics = {}
    with browser_lock(config):
        state = load_state(config)
        with Browser(config) as browser:
            done = set()

            def save(chat, url, title, messages):
                nonlocal changed_count
                path = config.store_dir() / "muse" / (chat + ".json")
                held = None
                try:
                    held = json.loads(path.read_text(encoding="utf-8"))
                    if not isinstance(held, dict):
                        held = None
                except (OSError, ValueError):
                    pass
                document, changed = merge_chat(
                    held, title or "Main chat", messages)
                if url:
                    state.setdefault("threads", {})[chat] = url
                # Write it whether or not the words moved. Hanabi drops a
                # store file it can't read without saying so, and a
                # rewrite is what repairs one an older version left in a
                # shape the app won't take.
                write_chat(config, chat, document)
                stored.add(chat)
                if changed or held is None:
                    changed_count += 1
                return chat

            def import_shot(shot, title):
                if not shot or not shot.get("composer"):
                    return None
                url = shot.get("url") or config.site_url
                if not config.same_site(url) or url in done:
                    return None
                done.add(url)
                messages = clean_messages(shot.get("messages"))
                if not messages:
                    deadline = time.monotonic() + 10
                    while time.monotonic() < deadline and not messages:
                        time.sleep(0.4)
                        messages = clean_messages(
                            browser.snapshot().get("messages"))
                if not messages:
                    return None
                return save(thread_chat_id(url), url, title, messages)

            def stub(index, row):
                """A row whose transcript didn't arrive, kept as a chat."""
                href = row.get("href") or ""
                title = (row.get("title") or "").strip() or "Muse chat"
                if href and config.same_site(href):
                    return save(thread_chat_id(href), href, title, [])
                name = "muse-row-" + hashlib.sha256(
                    ("%d\0%s" % (index, title)).encode()).hexdigest()[:16]
                return save(name, "", title, [])

            # Home first, with hydration already waited for.
            import_shot(browser.home(), "Main chat")
            rows = browser.threads()[:config.sync_limit]
            diagnostics = dict(browser.diagnostics)
            for index, row in enumerate(rows):
                href = row.get("href") or ""
                title = (row.get("title") or "").strip()
                if href and thread_chat_id(href) in stored:
                    continue
                shot, already = None, False
                for _ in range(2):
                    try:
                        shot = (browser.goto(href)
                                if href and config.same_site(href)
                                else browser.open_row(index))
                    except BridgeError:
                        shot = None
                    # A click the page swallowed leaves the previous chat
                    # on screen, and its address is one we've already
                    # saved. That's worth one more try, not a stub.
                    if shot and (shot.get("url") or "") not in done:
                        break
                    already = bool(shot)
                    shot = None
                if already:
                    # The row lands on a conversation that's already in
                    # the store -- the main chat's row does this every
                    # run. Stubbing it would duplicate it every run too.
                    continue
                chat = import_shot(shot, title) if shot else None
                if chat is None:
                    chat = stub(index, row)
                else:
                    # A stub from an earlier slow run shouldn't stand
                    # beside the real chat it was holding the place of.
                    earlier = "muse-row-" + hashlib.sha256(
                        ("%d\0%s" % (index, title or "Muse chat")).encode()
                    ).hexdigest()[:16]
                    if earlier != chat:
                        (config.store_dir() / "muse"
                         / (earlier + ".json")).unlink(missing_ok=True)
                        stored.discard(earlier)
            browser.home()
        save_state(config, state)
    # Evidence, not bookkeeping: how many of this run's chats the app
    # will read back out of the store, and where that store is.
    stored &= readable_chats(config)
    seen = len(stored)
    if seen:
        say("==> muse: %d chat%s in Hanabi's store at %s "
            "(%d changed this run)"
            % (seen, "" if seen == 1 else "s",
               config.store_dir() / "muse", changed_count))
        if not diagnostics.get("rows"):
            say("    The chat list itself showed no rows (%s), so side chats "
                "may be missing this run." % _diagnostic(diagnostics))
    else:
        say("==> muse: found no chats to import (%s). The page may still be "
            "loading or may have changed shape; new chats still work, and "
            "the next launch will try the import again."
            % _diagnostic(diagnostics))
    return seen, changed_count


def _diagnostic(held):
    return ("composer %s, hydration %s, %d message%s on home, Chats "
            "button %s, %d rows" % (
                "ready" if held.get("composer") else "missing",
                held.get("hydration") or "unknown",
                held.get("home_messages") or 0,
                "" if held.get("home_messages") == 1 else "s",
                "pressed" if held.get("chats_button") else "not found",
                held.get("rows") or 0))

# --- The completions server -------------------------------------------------


def completion(config, body, on_text, tick=lambda: None):
    """One turn, streamed through `on_text` as the reply so far."""
    with browser_lock(config):
        state = load_state(config)
        chat, url, prompt = plan_turn(body, state)
        with Browser(config) as browser:
            if url and config.same_site(url):
                try:
                    browser.goto(url)
                except BridgeError:
                    # A thread that won't open any more shouldn't strand
                    # the chat. Starting a fresh one loses Muse's copy of
                    # the context, so the history rides along this once.
                    state["threads"].pop(chat, None)
                    chat, url, prompt = plan_turn(body, state)
                    browser.new_chat()
            else:
                browser.new_chat()
            reply, landed = browser.send(prompt, on_text, tick)
        if chat and config.same_site(landed):
            state.setdefault("threads", {})[chat] = landed
            save_state(config, state)
        return reply


class Handler(BaseHTTPRequestHandler):
    config = None
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass  # prompts and replies don't belong in a log, even by length

    def _refuse_page(self):
        # Hanabi isn't a web page and sends no Origin. A page in some other
        # browser asking this port to spend the reader's account does.
        if self.headers.get("Origin"):
            self._json(403, {"error": {"message": "this bridge only answers "
                                                  "Hanabi on this Mac",
                                       "type": "invalid_request_error"}})
            return True
        return False

    def _json(self, status, document):
        body = json.dumps(document).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self._refuse_page():
            return
        path = urllib.parse.urlparse(self.path).path.rstrip("/") or "/"
        if path == "/health":
            self._json(200, {"ok": True, "service": SERVICE,
                             "chrome": cdp_up(self.config),
                             "cdp_port": self.config.cdp_port,
                             "site": self.config.origin})
        elif path in ("/v1/models", "/models"):
            self._json(200, {"object": "list", "data": [
                {"id": MODEL, "object": "model", "owned_by": "muse.ai"}]})
        else:
            self._json(404, {"error": {"message": "no such address here",
                                       "type": "invalid_request_error"}})

    def do_POST(self):
        if self._refuse_page():
            return
        path = urllib.parse.urlparse(self.path).path.rstrip("/")
        if path not in ("/v1/chat/completions", "/chat/completions"):
            self._json(404, {"error": {"message": "no such address here",
                                       "type": "invalid_request_error"}})
            return
        if "application/json" not in (self.headers.get("Content-Type") or ""):
            self._json(415, {"error": {"message": "send JSON",
                                       "type": "invalid_request_error"}})
            return
        try:
            length = int(self.headers.get("Content-Length") or 0)
            body = json.loads(self.rfile.read(min(length, 8 << 20)) or b"{}")
            if not isinstance(body, dict):
                raise ValueError
        except (ValueError, OSError):
            self._json(400, {"error": {"message": "the request wasn't JSON",
                                       "type": "invalid_request_error"}})
            return
        model = str(body.get("model") or MODEL)
        if body.get("stream") is True:
            self._stream(body, model)
        else:
            try:
                reply = completion(self.config, body, lambda text: None)
            except BridgeError as error:
                self._json(502, {"error": {"message": str(error),
                                           "type": "upstream_error"}})
                return
            self._json(200, {
                "id": "chatcmpl-" + secrets.token_hex(8),
                "object": "chat.completion", "created": int(time.time()),
                "model": model,
                "choices": [{"index": 0, "finish_reason": "stop",
                             "message": {"role": "assistant",
                                         "content": reply}}]})

    def _stream(self, body, model):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache, no-transform")
        self.send_header("Connection", "close")
        self.end_headers()
        ident = "chatcmpl-" + secrets.token_hex(8)
        created = int(time.time())
        sent = [""]
        last_write = [time.monotonic()]

        def write(text):
            try:
                self.wfile.write(text.encode())
                self.wfile.flush()
            except OSError:
                raise ClientGone()
            last_write[0] = time.monotonic()

        def frame(delta, finish=None):
            return "data: %s\n\n" % json.dumps({
                "id": ident, "object": "chat.completion.chunk",
                "created": created, "model": model,
                "choices": [{"index": 0, "delta": delta,
                             "finish_reason": finish}]})

        def on_text(whole):
            piece = whole[len(sent[0]):]
            sent[0] = whole
            if piece:
                write(frame({"content": piece}))

        def tick():
            # Muse can think for minutes before it says anything, and
            # Hanabi's read clock is much shorter than that. A comment
            # every few seconds keeps the stream honestly alive, and it's
            # also how a Stop is noticed while nothing is arriving.
            if time.monotonic() - last_write[0] > 5:
                write(": still working\n\n")

        try:
            write(frame({"role": "assistant"}))
            completion(self.config, body, on_text, tick)
            write(frame({}, "stop"))
            write("data: [DONE]\n\n")
        except ClientGone:
            pass
        except BridgeError as error:
            # Hanabi reads an error in the stream as the server's own
            # sentence and gives the reader their words back, which is
            # exactly right for "the Chrome window isn't signed in".
            with contextlib.suppress(ClientGone):
                write("data: %s\n\n" % json.dumps(
                    {"error": {"message": str(error),
                               "type": "upstream_error"}}))
                write("data: [DONE]\n\n")


def serve(config):
    Handler.config = config
    server = ThreadingHTTPServer(("127.0.0.1", config.port), Handler)
    server.daemon_threads = True
    return server


def healthy(config):
    """Our bridge, talking to the same Chrome this run settled on."""
    try:
        with urllib.request.urlopen(
                "http://127.0.0.1:%d/health" % config.port, timeout=2) as r:
            held = json.loads(r.read().decode())
            return (held.get("service") == SERVICE
                    and held.get("cdp_port") == config.cdp_port
                    and held.get("site") == config.origin)
    except (OSError, ValueError, urllib.error.URLError):
        return False


def main(argv):
    config = Config()
    if "--sync" in argv:
        sync(config, print)
        return 0
    server = serve(config)
    print("==> muse bridge: %s" % config.base_url, flush=True)
    with contextlib.suppress(KeyboardInterrupt):
        server.serve_forever()
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
