#!/usr/bin/env python3
"""Configured pages as panels, end to end, in a real window.

A tiny loopback server this script owns stands in for a service, and a
private home stands in for the reader. Two processes:

1. A fresh home. The script clicks two sidebar rows, Option-clicks the
   first one again, and asserts the tree plus three loaded native views,
   two of them in a drawn pane. The background tab is the interesting one:
   it's loaded at zero size, which is what keeps a tab switch from
   reloading it. The server sets a cookie on the first page and the driver
   checks the other pages sent it back, because one login across a panel's
   tabs is a claim about a data store and nothing else can prove it. It then
   presses inside a page with the real cursor, checks that pane focus moved
   and that a toast stands clear of both views, and closes the clicked page
   with Cmd+W while the page still holds the keyboard. The Spaces page also
   renders three small apps the way a real one does -- srcdoc, a blob made
   from fetched HTML, and a data frame -- and each frame's script beacons
   this server, because a loaded shell says nothing about whether the app
   inside it ran.
2. The same home again. Nothing is reseeded, so the split and the copies
   can only have come from the layout the first process wrote.

Captures come from the window server by window number, during the holds the
scripts declare, because the app's own screenshot path draws the Metal
frame and a native web view isn't in it. Everything runs against the
offline mock; the only network is the loopback server below.

    export PATH="$HOME/zig016/zig-aarch64-macos-0.16.0:$PATH"
    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 4 /usr/bin/python3 scripts/web_panels_proof.py \
        --exe output/dev/hanabi_uitest.exe

Pictures and logs land in output/web-panels-proof/. A Mac whose screen is
locked, or whose shell has no Screen Recording grant, still runs both
processes and says which pictures it couldn't take.
"""

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAGES = {
    "/": ("Home", "#17365d", "The front page, in a pane of its own."),
    "/thread/new": ("New chat", "#14532d", "A draft route."),
    "/spaces": ("Spaces", "#3d2b56", "The same login, another tab."),
    "/library/artifacts": ("Artifacts", "#5b3413", "The library."),
    "/thread/abc": ("Thread abc", "#631f2a", "A page reached by a link."),
}
REQUESTS = []


def space_frame(origin, kind, label, color):
    """A tiny app whose script paints itself and beacons only if it ran."""
    return (
        "<!doctype html><body style='margin:0;background:%s;color:#fff;"
        "font:20px -apple-system;padding:18px'><div id='app'>%s didn't run</div>"
        "<script>document.getElementById('app').textContent='%s rendered';"
        "new Image().src='%s/beacon/%s';</script></body>"
        % (color, label, label, origin, kind))


def spaces_apps(origin):
    docs = {
        "srcdoc": space_frame(origin, "srcdoc", "Srcdoc space", "#16794c"),
        "data": space_frame(origin, "data", "Data space", "#b45309"),
    }
    return (
        "<div id='spaces'></div><script>"
        "const docs=%s;"
        "const frame=()=>{const f=document.createElement('iframe');"
        "f.style='display:block;width:100%%;height:72px;border:0;margin-top:12px';"
        "document.getElementById('spaces').appendChild(f);return f;};"
        "frame().srcdoc=docs.srcdoc;"
        "const blob=frame();"
        "fetch('/space-app').then(r=>r.text()).then(html=>{"
        "blob.src=URL.createObjectURL(new Blob([html],{type:'text/html'}));});"
        "frame().src='data:text/html;charset=utf-8,'+encodeURIComponent(docs.data);"
        # The frame documents carry scripts of their own, and an unescaped
        # closing tag would end this one and spill the rest onto the page.
        "</script>" % json.dumps(docs).replace("</", "<\\/"))


class Service(BaseHTTPRequestHandler):
    def do_GET(self):
        origin = "http://" + self.headers["Host"]
        if self.path.startswith("/beacon/"):
            REQUESTS.append((self.path, self.headers.get("Cookie", "")))
            self.send_response(204)
            self.end_headers()
            return
        if self.path == "/space-app":
            REQUESTS.append((self.path, self.headers.get("Cookie", "")))
            body = space_frame(origin, "blob", "Blob space", "#2563eb").encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        title, color, said = PAGES.get(
            self.path, ("Missing", "#333333", "Nothing here."))
        cookie = self.headers.get("Cookie", "")
        REQUESTS.append((self.path, cookie))
        known = "hanabi_proof=kept" in cookie
        body = (
            "<!doctype html><title>%s</title>"
            "<body style='margin:0;background:%s;color:#fff;"
            "font:28px -apple-system;padding:48px'>"
            "<p style='opacity:.7;font-size:16px'>%s</p><h1>%s</h1>"
            "<p>%s</p><p>%s</p>"
            "<p><a style='color:#fff' href='/thread/abc'>Open a thread</a></p>"
            "%s</body>" % (title, color, self.path, title, said,
                         "Signed in: the cookie came back." if known
                         else "First visit: setting the cookie now.",
                         spaces_apps(origin) if self.path == "/spaces" else "")
        ).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        if not known:
            self.send_header("Set-Cookie", "hanabi_proof=kept; Path=/")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def capture(window, out):
    out.parent.mkdir(parents=True, exist_ok=True)
    # HANABI_SCREENCAPTURE names a wrapper with screencapture's arguments,
    # for a shell whose Screen Recording grant lives in another process.
    tool = shlex.split(os.environ.get("HANABI_SCREENCAPTURE", "screencapture"))
    done = subprocess.run(
        [*tool, "-x", "-o", "-l%d" % window, str(out)],
        capture_output=True, text=True)
    return done.returncode == 0 and out.is_file() and out.stat().st_size > 10000


class Sidecar(threading.Thread):
    """Watch a log and photograph the window each capture receipt names."""

    def __init__(self, log, out):
        super().__init__(daemon=True)
        self.log, self.out = log, out
        self.done = threading.Event()
        self.shot = False

    def run(self):
        seen = set()
        while not self.done.is_set():
            try:
                lines = self.log.read_text(errors="replace").splitlines()
            except OSError:
                lines = []
            for line in lines:
                if line in seen:
                    continue
                seen.add(line)
                receipt = re.search(
                    r"\[capture-receipt\] name=(\S+) .* window=(\d+) owned=1",
                    line)
                if receipt:
                    # The toast gets a picture of its own. Photographing it
                    # over the pages shot would leave the run with one claim
                    # and no evidence for the other.
                    out = (self.out.with_name(self.out.stem + "-toast.png")
                           if receipt.group(1) == "toast" else self.out)
                    self.shot = capture(int(receipt.group(2)), out) or self.shot
            time.sleep(0.05)


def run_process(exe, script, home, settings, out, name):
    log = out / (name + ".log")
    env = {
        **os.environ,
        "HOME": str(home),
        "HANABI_CONFIG": str(home / "no-such-config.json"),
        "HANABI_SETTINGS_JSON": str(settings),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_BACKEND": "mock",
        "HANABI_E2E_WINDOWED": "1",
        "HANABI_MOCK_NOW": "1781524800",
        # The runner's private namespace, spelled the way run_ui_tests.sh
        # spells it. A windowed run refuses anything else, because the
        # general boards are the reader's.
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-web-panels-%d-1" % os.getpid(),
        "TZ": "UTC",
    }
    env.pop("HANABI_WEB_PANEL", None)
    sidecar = Sidecar(log, out / (name + ".png"))
    with open(log, "wb") as handle:
        process = subprocess.Popen(
            [str(exe), "--e2e", str(script)], cwd=ROOT, env=env,
            stdout=handle, stderr=subprocess.STDOUT)
        sidecar.start()
        try:
            code = process.wait(timeout=180)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            code = -1
        time.sleep(0.3)
        sidecar.done.set()
        sidecar.join(timeout=5)
    text = log.read_text(errors="replace")
    for line in text.splitlines():
        if "[web-panel-proof]" in line or "[toast-proof]" in line or "E2E ERROR" in line:
            print("  " + line)
    if code != 0:
        print("web panels proof: %s failed with %s; log at %s" % (name, code, log))
        print("\n".join(text.splitlines()[-40:]))
        return None
    print("  %s: pass" % name)
    return sidecar.shot


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "web-panels-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe), Path(args.out)
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-web-proof.", dir="/tmp"))
    server = ThreadingHTTPServer(("127.0.0.1", 0), Service)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        home = work / "home"
        held = home / "Library" / "Application Support" / "hanabi"
        held.mkdir(parents=True)
        first = ROOT / "tests/restart/web_panels_first.e2e"
        found = re.search(r"^# settings:[ \t]*(.*)$", first.read_text(), re.M)
        (held / "settings.json").write_text(found.group(1) + "\n")
        # The whole fixture: one panel, four routes, no backend. The port is
        # the server's own, so nothing here can reach a real service.
        settings = work / "settings.json"
        settings.write_text(json.dumps({"web_panels": [{
            "id": "notes", "name": "Notes",
            "url": "http://127.0.0.1:%d/" % port,
            "placement": "panel", "width": 640,
            "links": [
                {"id": "home", "name": "Home", "path": "/"},
                {"id": "new-chat", "name": "New chat", "path": "/thread/new"},
                {"id": "spaces", "name": "Spaces", "path": "/spaces"},
                {"id": "artifacts", "name": "Artifacts",
                 "path": "/library/artifacts"},
            ]}]}, indent=2) + "\n")
        print("=== web panels proof: http://127.0.0.1:%d, two real windows ===" % port)

        shots = {}
        for name, script in (("01-pages", first),
                             ("02-restarted",
                              ROOT / "tests/restart/web_panels_second.e2e")):
            got = run_process(exe, script, home, settings, out, name)
            if got is None:
                return 1
            shots[name] = got
            if name == "01-pages":
                layout = (held / "layout-document.json").read_text()
                if "127.0.0.1" in layout or "http" in layout:
                    print("the layout stored an address: %s" % layout)
                    return 1
                print("  the layout holds panel, link and copy ids, and no address")
                sent = [path for path, cookie in REQUESTS
                        if "hanabi_proof=kept" in cookie]
                if "/spaces" not in sent:
                    print("no second tab sent the first tab's cookie: %r" % REQUESTS)
                    return 1
                print("  Spaces sent the cookie Home was given: one login")
                beaconed = [path for path, _ in REQUESTS
                            if path.startswith("/beacon/")]
                missing = [kind for kind in ("srcdoc", "blob", "data")
                           if "/beacon/" + kind not in beaconed]
                if missing:
                    print("space frames that never ran: %s (beacons %r)"
                          % (", ".join(missing), beaconed))
                    return 1
                print("  srcdoc, blob and data space frames all ran their scripts")

        for name, shot in shots.items():
            print("  %s.png: %s" % (name, "captured" if shot else
                                     "not captured (locked screen, or no "
                                     "Screen Recording grant for this shell)"))
        print("web panels proof: both processes passed; logs in %s" % out)
        return 0
    finally:
        server.shutdown()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
