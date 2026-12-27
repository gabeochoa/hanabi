#!/usr/bin/env python3
"""`make muse`: one command from a fresh clone to Muse chats in Hanabi.

    make muse

The default now uses Muse's published Gadget protocol, so there's no
Chrome in the path at all. The first run asks for an SDK token with hidden
input, advertises this Mac over Bluetooth while the reader approves it in
the Muse phone app, and saves the paired credentials privately. Every run
after that starts the loopback bridge, points Hanabi's muse row at it, and
launches the app, while the bridge imports the main conversation and
finished Spaces behind the window. Hanabi watches its chat store, so the
fresh chats appear in the sidebar when the import lands rather than holding
the launch until it does. Quitting Hanabi stops what this run started.

The bridge goes to Butterfly as a muse service before the window opens,
so the chats arrive through the same process every other service does
and the client holds no address for the bridge at all. The local
settings row is still kept pointing at the bridge, because the proofs
drive the app straight off that file and a launch whose Butterfly
won't start should still open Muse the way it always did.

`make muse-web` keeps the older dedicated-Chrome route as a fallback. That
route still imports the sidebar it can see and types into the real page;
the reader's everyday Chrome is never touched either way. `make muse-pair`
does only the one-time pairing, for somebody who wants that step on its own.
"""

import contextlib
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import butterfly_launch  # noqa: E402
import muse_bridge  # noqa: E402
import muse_gadget_bridge  # noqa: E402
from muse_bridge import BridgeError, Browser, Config  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
CHROMES = (
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "/Applications/Chromium.app/Contents/MacOS/Chromium",
    "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
    "/Applications/Brave Browser.app/Contents/MacOS/Brave Browser",
)


def find_chrome(config):
    if config.chrome:
        return config.chrome
    for candidate in CHROMES:
        if os.access(candidate, os.X_OK):
            return candidate
    for name in ("google-chrome", "google-chrome-stable", "chromium",
                 "chromium-browser", "microsoft-edge", "brave"):
        found = shutil.which(name)
        if found:
            return found
    raise BridgeError("`make muse` needs Google Chrome or Chromium "
                      "installed, and didn't find either")


def port_free(port):
    with socket.socket() as probe:
        return probe.connect_ex(("127.0.0.1", port)) != 0


def free_port(start):
    for port in range(start, start + 50):
        if port_free(port):
            return port
    raise BridgeError("no free port near %d for the Muse bridge" % start)


def recorded_chrome(config):
    """The Chrome this script started for this profile, if it's still that.

    The record alone isn't proof, since a pid can be reused by anything.
    The process has to still be carrying this profile and this debugging
    port on its command line.
    """
    try:
        record = json.loads(config.chrome_record.read_text(encoding="utf-8"))
        pid = int(record["pid"])
    except (OSError, ValueError, KeyError, TypeError):
        return None
    done = subprocess.run(["ps", "-p", str(pid), "-o", "command="],
                          capture_output=True, text=True)
    command = done.stdout.strip()
    if (str(config.profile) in command
            and "--remote-debugging-port=%s" % record.get("port") in command):
        return record
    return None


def launch_chrome(config, headless):
    config.config_dir.mkdir(parents=True, exist_ok=True)
    config.profile.mkdir(parents=True, exist_ok=True)
    args = [
        find_chrome(config),
        "--user-data-dir=%s" % config.profile,
        "--remote-debugging-port=%d" % config.cdp_port,
        "--remote-debugging-address=127.0.0.1",
        "--no-first-run", "--no-default-browser-check",
        "--window-size=1280,900",
    ]
    if headless:
        args += ["--headless=new", "--disable-gpu"]
    args.append(config.site_url)
    log = open(config.config_dir / "muse-chrome.log", "ab")
    # No new session here: Chrome needs the login session it was launched
    # from, and a detached one on a Mac can open a window whose network
    # service never loads a page.
    process = subprocess.Popen(args, stdout=log, stderr=log)
    config.chrome_record.write_text(json.dumps(
        {"pid": process.pid, "port": config.cdp_port,
         "headless": bool(headless)}, indent=2) + "\n", encoding="utf-8")
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        if muse_bridge.cdp_up(config):
            return process
        if process.poll() is not None:
            break
        time.sleep(0.25)
    stop(process)
    raise BridgeError("Chrome didn't open the Muse profile; it may "
                      "already be open in another window, so close that "
                      "window and run `make muse` again")


def stop(process):
    if process is None or process.poll() is not None:
        return
    process.terminate()
    with contextlib.suppress(subprocess.TimeoutExpired):
        process.wait(timeout=8)
    if process.poll() is None:
        process.kill()
        with contextlib.suppress(subprocess.TimeoutExpired):
            process.wait(timeout=5)


def stop_recorded(config):
    record = recorded_chrome(config)
    if not record:
        return
    with contextlib.suppress(OSError):
        os.kill(int(record["pid"]), signal.SIGTERM)
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and muse_bridge.cdp_up(config):
        time.sleep(0.25)


def wait_signed_in(config, timeout, process=None):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process is not None and process.poll() is not None:
            return False
        try:
            with Browser(config) as browser:
                while time.monotonic() < deadline:
                    if browser.signed_in():
                        return True
                    if process is not None and process.poll() is not None:
                        return False
                    time.sleep(0.5)
        except (BridgeError, OSError):
            time.sleep(1)  # the tab may be mid-navigation to sign-in
    return False


def ensure_chrome(config, say=print):
    """A signed-in dedicated Chrome. Answers the process we started, if any."""
    if muse_bridge.cdp_up(config):
        record = recorded_chrome(config)
        if record is None:
            # Somebody else's debugging port. Borrowing it could mean
            # typing into a browser this script has no business touching.
            config.cdp_port = free_port(config.cdp_port + 1)
        elif wait_signed_in(config, 20):
            config.signed_in_marker.touch()
            return None
        elif record.get("headless"):
            say("==> muse: the saved sign-in has expired")
            stop_recorded(config)
        else:
            say("==> muse: sign into muse.ai in the Chrome window that's "
                "already open — Hanabi will launch automatically as soon "
                "as you're signed in.")
            if wait_signed_in(config, login_timeout(config)):
                config.signed_in_marker.touch()
                return None
            raise BridgeError("the Muse Chrome window still isn't signed in")

    if not port_free(config.cdp_port):
        config.cdp_port = free_port(config.cdp_port + 1)
    if config.signed_in_marker.exists():
        process = launch_chrome(config, headless=True)
        if wait_signed_in(config, 30, process):
            say("==> muse: signed in, with Chrome running in the background")
            return process
        say("==> muse: the saved sign-in has expired")
        stop(process)

    process = launch_chrome(config, headless=False)
    say("==> muse: sign into muse.ai in the Chrome window that just "
        "opened — Hanabi will launch automatically as soon as you're "
        "signed in.")
    say("    This is Hanabi's own Chrome profile, so your everyday Chrome "
        "and its sign-ins aren't touched. You should only have to do this "
        "once.")
    if not wait_signed_in(config, login_timeout(config), process):
        stop(process)
        raise BridgeError("the Muse Chrome window still isn't signed in, so "
                          "Hanabi didn't launch")
    config.signed_in_marker.touch()
    say("==> muse: signed in")
    return process


def login_timeout(config):
    return float(config.env.get("HANABI_MUSE_LOGIN_TIMEOUT") or 900)


def ensure_bridge(config, say=print):
    """The bridge on loopback. Answers the process we started, if any."""
    if muse_bridge.healthy(config):
        say("==> muse: the bridge is already running at %s" % config.base_url)
        return None
    if not port_free(config.port):
        config.port = free_port(config.port + 1)
    config.config_dir.mkdir(parents=True, exist_ok=True)
    log = open(config.config_dir / "muse-bridge.log", "ab")
    env = dict(os.environ)
    # The bridge has to land on the ports this run settled on, which may
    # not be the defaults when something else held one.
    env["HANABI_MUSE_CDP_PORT"] = str(config.cdp_port)
    env["HANABI_MUSE_BRIDGE_PORT"] = str(config.port)
    process = subprocess.Popen(
        [sys.executable, str(ROOT / "scripts" / "muse_bridge.py"), "--serve"],
        cwd=ROOT, env=env, stdout=log, stderr=log, start_new_session=True)
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if muse_bridge.healthy(config):
            say("==> muse: bridge running at %s" % config.base_url)
            return process
        if process.poll() is not None:
            break
        time.sleep(0.2)
    stop(process)
    raise BridgeError("the Muse bridge didn't start; its log is at %s"
                      % (config.config_dir / "muse-bridge.log"))


def point_settings(config):
    done = subprocess.run(
        [sys.executable, str(ROOT / "scripts" / "open_chat_provider.py"),
         "--local-bridge", config.base_url], cwd=ROOT)
    if done.returncode != 0:
        raise BridgeError(".settings.json couldn't be pointed at the "
                          "Muse bridge")


def hand_to_butterfly(config, say=print):
    """Butterfly's address, once it holds this bridge as a muse service.

    Nothing when it wouldn't start or wouldn't take the service: the
    settings row point_settings just wrote still describes the bridge
    exactly, so the launch goes direct rather than not at all.
    """
    from backend_settings import find
    settings = find(os.getcwd(), str(ROOT))
    # The row the reader may have named and modelled by hand. This run
    # owns the address, the way point_settings owns it; the rest is theirs.
    row = {}
    if settings:
        with contextlib.suppress(OSError, ValueError):
            held = json.loads(Path(settings).read_text(encoding="utf-8"))
            row = next((r for r in held.get("chat_providers", [])
                        if isinstance(r, dict) and r.get("id") == "muse"), {})
    provider = {
        "id": "muse",
        "name": row.get("name") or "Muse",
        "kind": "muse",
        "base_url": config.base_url,
        "send_chat_id": True,
    }
    if row.get("models"):
        provider["models"] = row["models"]
    if row.get("model") or not row.get("models"):
        provider["model"] = row.get("model") or "muse-spark"
    try:
        url = butterfly_launch.ensure(settings, say=say)
        butterfly_launch.post(url, "/api/butterfly/providers", provider)
    except butterfly_launch.ButterflyError as error:
        say("==> muse: %s, so Hanabi will talk to the bridge directly" % error)
        return None
    say("==> muse: Butterfly holds the bridge as a muse service")
    return url


def ensure_gadget_bridge(config, say=print):
    """The Gadget bridge, listening. Its import runs behind the window."""
    if muse_gadget_bridge.healthy(config):
        say("==> muse: the Gadget bridge is already running at %s"
            % config.base_url)
        # An already-running bridge still refreshes history and Spaces, so
        # relaunching Hanabi doesn't show yesterday's main chat. It answers
        # as soon as the import has started.
        import urllib.request
        try:
            request = urllib.request.Request(
                "http://127.0.0.1:%d/refresh" % config.port, data=b"",
                method="POST")
            urllib.request.urlopen(request, timeout=5).read()
        except Exception as error:
            say("==> muse: couldn't refresh the running bridge (%s)" % error)
        return None
    if not port_free(config.port):
        config.port = free_port(config.port + 1)
    config.config_dir.mkdir(parents=True, exist_ok=True)
    log = open(config.config_dir / "muse-gadget-bridge.log", "ab")
    env = dict(os.environ)
    env["HANABI_MUSE_BRIDGE_PORT"] = str(config.port)
    process = subprocess.Popen(
        [sys.executable, str(ROOT / "scripts" / "muse_gadget_bridge.py"),
         "--serve"], cwd=ROOT, env=env, stdout=log, stderr=log,
        start_new_session=True)
    # A loopback server and a thread start. Anything longer than this is a
    # bridge that isn't coming up, and saying so beats a silent terminal.
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if muse_gadget_bridge.healthy(config):
            say("==> muse: Gadget bridge running at %s, importing in the "
                "background; Spaces are at http://127.0.0.1:%d/spaces/"
                % (config.base_url, config.port))
            return process
        if process.poll() is not None:
            break
        time.sleep(0.02)
    stop(process)
    raise BridgeError("the Muse Gadget bridge didn't start; its log is at %s"
                      % (config.config_dir / "muse-gadget-bridge.log"))


def setup_gadget(config, say=print):
    muse_gadget_bridge.pair(config, say)
    bridge = ensure_gadget_bridge(config, say)
    try:
        point_settings(config)
    except BaseException:
        stop(bridge)
        raise
    return None, bridge


def setup(config, say=print):
    """The web fallback. Answers (chrome, bridge) to clean up."""
    chrome = ensure_chrome(config, say)
    try:
        try:
            muse_bridge.sync(config, say)
        except Exception as error:  # a partial sidebar still beats no launch
            say("==> muse: couldn't import the existing chats this time "
                "(%s); new chats still work" % error)
        bridge = ensure_bridge(config, say)
        point_settings(config)
    except BaseException:
        stop(chrome)
        raise
    return chrome, bridge


def main(argv):
    args = argv[1:]
    mode = "gadget"
    if args[:1] in (["--web"], ["--pair"]):
        mode, args = args[0][2:], args[1:]
    command = args or ["make", "run"]
    config = Config()
    chrome = bridge = None
    try:
        if mode == "pair":
            muse_gadget_bridge.pair(config)
            print("==> muse: this Mac is paired; `make muse` will go "
                  "straight to Hanabi")
            return 0
        chrome, bridge = setup(config) if mode == "web" \
            else setup_gadget(config)
        env = dict(os.environ)
        url = hand_to_butterfly(config)
        if url:
            env["HANABI_BUTTERFLY_URL"] = url
        else:
            # An address that didn't take the service shouldn't turn a
            # working bridge into an unavailable window.
            env.pop("HANABI_BUTTERFLY_URL", None)
        print("==> muse: launching Hanabi; Muse chats are under MUSE in the "
              "sidebar")
        process = subprocess.Popen(command, cwd=ROOT, env=env)
        try:
            return process.wait()
        except KeyboardInterrupt:
            # The terminal already sent the interrupt to Hanabi too, since
            # it shares this process group. Give it a moment to go.
            with contextlib.suppress(subprocess.TimeoutExpired):
                return process.wait(timeout=10)
            process.terminate()
            return process.wait()
    except BridgeError as error:
        print("make muse: %s" % error, file=sys.stderr)
        return 2
    finally:
        stop(bridge)
        stop(chrome)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
