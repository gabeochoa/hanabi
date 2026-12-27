#!/usr/bin/env python3
"""Start Butterfly for a launch, or find the one already running.

    /usr/bin/python3 scripts/butterfly_launch.py [--settings FILE]

The address is the only thing on stdout, because the launch scripts
capture it and export it as HANABI_BUTTERFLY_URL. Anything worth reading
goes to stderr.

Three scripts want the same answer here -- `make run`, `make live` and
`make muse` -- and the answer has rules that shouldn't drift between
them. A Butterfly somebody named in HANABI_BUTTERFLY_URL is used as
named, whether or not it answers: spawning a local one over an explicit
address would silently give the reader different services from the ones
they asked for, and the app already says plainly when that address is
quiet. Otherwise a healthy Butterfly on the default loopback port is
reused, and only a port with nothing on it gets a new process, detached
so it outlives the launch that started it the way a service should.

A failure to start one is the caller's to decide about. The launch
scripts say so and run the way they ran before Butterfly existed, which
keeps a broken helper from costing anybody their window; nothing here
pretends the address answered.

HANABI_BUTTERFLY_LISTEN moves the local instance (host:port), which is
how a second checkout or a proof keeps its Butterfly apart from the one
somebody's using all day.
"""

import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_LISTEN = "127.0.0.1:18620"


class ButterflyError(Exception):
    pass


def _request(url, path, body=None, timeout=2):
    headers = {"Accept": "application/json"}
    token = os.environ.get("HANABI_BUTTERFLY_TOKEN", "")
    if token:
        headers["Authorization"] = "Bearer " + token
    data = None
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    request = urllib.request.Request(url + path, data=data, headers=headers,
                                     method="POST" if body is not None else "GET")
    with urllib.request.urlopen(request, timeout=timeout) as answer:
        return json.loads(answer.read().decode("utf-8") or "{}")


def healthy(url):
    """Butterfly, specifically. Something else holding the port isn't
    adopted as the reader's services."""
    try:
        answer = _request(url, "/api/butterfly/health", timeout=1)
    except Exception:
        return False
    return isinstance(answer, dict) and answer.get("ok") is True \
        and "version" in answer


def _providers_dir_matches(url, settings=None):
    """A running Butterfly serves the folder it started with. Reusing it
    under a different HANABI_PROVIDERS_DIR would show one set of
    services while the reader edits another, so that's a refusal with
    the way out in it rather than a quiet adoption."""
    wanted = os.environ.get("HANABI_PROVIDERS_DIR", "")
    if not wanted and not settings:
        return
    try:
        document = _request(url, "/api/butterfly/settings?butterfly=1", timeout=5)
    except Exception:
        return  # health said yes; the app's own fetch will say the rest
    served = (document.get("butterfly") or {}).get("providers_dir") or ""
    if served and os.path.realpath(os.path.expanduser(served)) != \
            os.path.realpath(os.path.expanduser(wanted)):
        raise ButterflyError(
            "the Butterfly at %s serves a different providers folder "
            "from HANABI_PROVIDERS_DIR; point HANABI_BUTTERFLY_URL or "
            "HANABI_BUTTERFLY_LISTEN at another instance" % url)
    served_settings = (document.get("butterfly") or {}).get("settings") or ""
    if settings and served_settings and \
            os.path.realpath(os.path.expanduser(served_settings)) != \
            os.path.realpath(os.path.expanduser(str(settings))):
        raise ButterflyError(
            "the Butterfly at %s serves a different settings file; "
            "point HANABI_BUTTERFLY_LISTEN at another instance" % url)
    if settings and not served_settings:
        raise ButterflyError(
            "the Butterfly at %s started without a settings file; "
            "point HANABI_BUTTERFLY_LISTEN at another instance" % url)


def ensure(settings=None, say=lambda line: print(line, file=sys.stderr)):
    """The address to export. Raises ButterflyError when no Butterfly
    could be started; a named one is answered without being probed."""
    named = os.environ.get("HANABI_BUTTERFLY_URL", "")
    if named:
        return named
    listen = os.environ.get("HANABI_BUTTERFLY_LISTEN") or DEFAULT_LISTEN
    url = "http://" + listen
    if healthy(url):
        _providers_dir_matches(url, settings)
        return url

    daemon = ROOT / "scripts" / "butterfly.py"
    if not daemon.is_file():
        raise ButterflyError("scripts/butterfly.py isn't in this checkout")
    args = [sys.executable or "/usr/bin/python3", str(daemon),
            "--listen", listen]
    if settings:
        args += ["--settings", str(settings)]
    if os.environ.get("HANABI_PROVIDERS_DIR"):
        args += ["--providers-dir", os.environ["HANABI_PROVIDERS_DIR"]]
    if os.environ.get("HANABI_BUTTERFLY_LISTEN") and \
            not os.environ.get("HANABI_BUTTERFLY_SOCKET"):
        # A second instance doesn't take the first one's socket. TCP is
        # the transport the client uses either way.
        args += ["--socket", "none"]
    # The token travels in the environment it already lives in, never in
    # argv, where every process list on the machine could read it.
    log_dir = Path.home() / ".local" / "state" / "hanabi"
    try:
        log_dir.mkdir(parents=True, exist_ok=True)
        log = open(log_dir / "butterfly.log", "ab")
    except OSError:
        log = subprocess.DEVNULL
    try:
        process = subprocess.Popen(args, cwd=ROOT, stdin=subprocess.DEVNULL,
                                   stdout=log, stderr=log,
                                   start_new_session=True)
    except OSError as error:
        raise ButterflyError("Butterfly couldn't start (%s)" % error)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if healthy(url):
            say("==> butterfly: running at %s" % url)
            return url
        if process.poll() is not None:
            break
        time.sleep(0.05)
    raise ButterflyError(
        "Butterfly didn't come up at %s; its log is at %s"
        % (url, log_dir / "butterfly.log"))


def post(url, path, body, timeout=20):
    try:
        return _request(url, path, body, timeout=timeout)
    except urllib.error.HTTPError as error:
        detail = ""
        try:
            held = json.loads(error.read().decode("utf-8") or "{}")
            if isinstance(held, dict):
                detail = held.get("error") or held.get("detail") or ""
        except Exception:
            pass
        raise ButterflyError(detail or "Butterfly answered HTTP %d" % error.code)
    except Exception as error:
        raise ButterflyError("Butterfly didn't answer at %s (%s)" % (url, error))


def main(argv):
    args = argv[1:]
    settings = None
    if args[:1] == ["--settings"] and len(args) == 2:
        settings = args[1]
    elif args:
        print("butterfly_launch.py: it takes --settings FILE, or nothing",
              file=sys.stderr)
        return 2
    try:
        print(ensure(settings))
    except ButterflyError as error:
        print("==> butterfly: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
