#!/usr/bin/env python3
"""Butterfly, end to end, in real windows.

Two copies of the real scripts/butterfly.py run as subprocesses, and
Hanabi is told nothing but where the local one is. That last part is the
whole claim, so this script is careful about it: the service files, the
keys and the studio's token live in the Butterflies' own folders and
environments, and the app's environment carries HANABI_BUTTERFLY_URL
plus the mock backend that stands behind t2.

1. The local Butterfly serves a Unix socket and loopback HTTP from one
   handler. Its providers folder holds an OpenAI-compatible service and
   a butterfly_remote pointing at the studio Butterfly, which sits on
   another loopback port with a providers folder and a model server of
   its own. Both services appear in their own sidebar sections, the
   script starts a chat in each and puts one in a split beside the
   other, and both replies stream through Butterfly. The studio reply
   crosses two Butterflies, because the local one never dials the
   server behind the remote.
2. A fresh home and a Butterfly with no services yet drive the Connect
   Service sheet for real: Settings lists nothing, the sheet tests a
   loopback model server before anything is saved, and Save puts the
   new section in the sidebar without a relaunch.

The completions servers behind the first window each hold a key the
client must never see, one in the local Butterfly's environment and one
in a key file beside the studio's providers. This script counts what
reached each server and checks the bearer key on every request, then
reads the app's log, chat store and layout looking for keys that should
never have arrived. A picture can show two transcripts; the servers are
what say Butterfly injected the right key on each hop.

    export PATH="$HOME/zig016/zig-aarch64-macos-0.16.0:$PATH"
    ~/bin/with-cores 4 zig build uitest-build
    ~/bin/with-cores 4 /usr/bin/python3 scripts/butterfly_proof.py

Pictures and logs land in output/butterfly-proof/. A Mac whose screen is
locked, or whose shell has no Screen Recording grant, still runs every
process: the app's own frame captures don't need the grant, and the
script says which window pictures it couldn't take.
"""

import argparse
import http.client
import json
import os
import re
import select
import shlex
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DESK_KEY = "desk-key-that-must-stay-in-butterfly"
STUDIO_KEY = "studio-key-that-must-stay-in-the-studio"
STUDIO_TOKEN = "studio-butterfly-token-the-client-never-holds"
SECRETS = (DESK_KEY, STUDIO_KEY, STUDIO_TOKEN)

GARDEN = """## A balcony garden that earns its space

Six hours of sun is plenty for the crops that taste best picked minutes
before dinner. Start with three containers rather than a whole railing.

- **Cherry tomatoes** in the deepest pot, staked before they ask for it
- **Cut-and-come-again lettuce**, resown every three weeks
- **Herbs together**, basil nearest the door

Seattle July does most of the work for you. Your job is steady water and
not planting the tomatoes until the nights stay above 50 degrees."""

SOURDOUGH = """## Fix the proof before the recipe

Dense sourdough is almost always a fermentation problem wearing a recipe
costume. Before you change flour or hydration, check the two things that
decide whether the dough ever had a chance.

1. **The starter.** It should double within six hours of feeding, and
   smell fruity rather than sharp.
2. **The bulk ferment.** You're looking for about 50 percent rise, a
   domed top, and bubbles at the edges. The clock is a suggestion; the
   dough isn't.

Bake the same recipe three times with only the ferment changing. You'll
learn more from that than from three new recipes."""

LOCAL = """### The local server answered

This reply only exists so the server behind the onboarding sheet is a
real completions server rather than a models endpoint wearing a coat."""


class ProofError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise ProofError(message)


class CompletionsServer:
    """A loopback model server that remembers exactly what reached it.

    Replies stream as server-sent events in several chunks with real
    pauses between them, split wherever they fall. A reply that arrived
    in one write wouldn't prove Butterfly streams, and the parser
    shouldn't get to assume tidy boundaries either -- doubly so for the
    studio reply, which two proxies have to pass through chunk by chunk.
    """

    def __init__(self, model, reply):
        self.model, self.reply = model, reply
        self.requests = []
        self.lock = threading.Lock()
        held = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                with held.lock:
                    held.requests.append({
                        "method": "GET", "path": self.path,
                        "auth": self.headers.get("Authorization", "")})
                if self.path != "/v1/models":
                    self.send_response(404)
                    self.end_headers()
                    return
                body = json.dumps({"data": [{"id": held.model}]}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                payload = json.loads(self.rfile.read(length) or b"{}")
                with held.lock:
                    held.requests.append({
                        "method": "POST", "path": self.path,
                        "auth": self.headers.get("Authorization", ""),
                        "body": payload})
                if self.path != "/v1/chat/completions":
                    self.send_response(404)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                for at in range(0, len(held.reply), 90):
                    piece = held.reply[at:at + 90]
                    frame = "data: %s\n\n" % json.dumps(
                        {"choices": [{"delta": {"content": piece}}]})
                    self.wfile.write(frame.encode())
                    self.wfile.flush()
                    time.sleep(0.08)
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.flush()

            def log_message(self, *args):
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_address[1]
        self.url = "http://127.0.0.1:%d/v1" % self.port
        threading.Thread(target=self.server.serve_forever,
                         daemon=True).start()

    def posts(self):
        with self.lock:
            return [r for r in self.requests if r["method"] == "POST"]

    def seen(self):
        with self.lock:
            return list(self.requests)


class ButterflyProcess:
    """The real scripts/butterfly.py, as a subprocess with its own home.

    Importing the handler would prove the handler. A subprocess proves
    the thing Hanabi actually meets: the command line, the providers
    folder it reads on its own, the ports it really binds, and the one
    JSON ready line scripts parse.
    """

    def __init__(self, work, name, providers, out, socket_path=None,
                 extra_env=None):
        home = work / (name + "-butterfly-home")
        home.mkdir(parents=True)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("HANABI_", "XDG_"))}
        env.update({"HOME": str(home), **(extra_env or {})})
        self.log = out / (name + "-butterfly.log")
        self.handle = open(self.log, "wb")
        args = [sys.executable or "/usr/bin/python3",
                str(ROOT / "scripts" / "butterfly.py"), "start",
                "--listen", "127.0.0.1:0",
                "--socket", str(socket_path) if socket_path else "none",
                "--providers-dir", str(providers),
                "--settings", "none", "--name", name.capitalize(),
                # No journal provider runs here, but the default port
                # belongs to whatever Butterfly somebody's using.
                "--proxy-listen", "127.0.0.1:0"]
        self.process = subprocess.Popen(
            args, cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE, stderr=self.handle, text=True)
        ready, _, _ = select.select([self.process.stdout], [], [], 15)
        line = self.process.stdout.readline() if ready else ""
        if not line:
            self.stop()
            raise ProofError(
                "the %s Butterfly never printed its ready line; log at %s"
                % (name, self.log))
        self.ready = json.loads(line)
        self.url = self.ready["url"]
        require(self.ready.get("ok") and self.url,
                "the %s Butterfly's ready line wasn't one: %r" % (name, line))

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.handle.close()


def capture(window, out):
    out.parent.mkdir(parents=True, exist_ok=True)
    tool = shlex.split(os.environ.get("HANABI_SCREENCAPTURE", "screencapture"))
    done = subprocess.run([*tool, "-x", "-o", "-l%d" % window, str(out)],
                          capture_output=True, text=True)
    return done.returncode == 0 and out.is_file() and out.stat().st_size > 10000


class Sidecar(threading.Thread):
    """Watch a log and photograph the window each capture receipt names."""

    def __init__(self, log, out):
        super().__init__(daemon=True)
        self.log, self.out = log, out
        self.done = threading.Event()
        self.shots = {}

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
                    out = self.out.with_name(
                        "%s-%s.png" % (self.out.stem, receipt.group(1)))
                    self.shots[receipt.group(1)] = (
                        out if capture(int(receipt.group(2)), out) else None)
            time.sleep(0.05)


def run_window(exe, script, home, butterfly_url, out, name):
    """One real Hanabi window, configured with Butterfly and the mock."""
    log = out / (name + ".log")
    env = dict(os.environ)
    # A private home only counts if nothing in the environment points
    # back out of it, and "nothing but Butterfly" only counts if no
    # settings file or key rides along either.
    for knob in list(env):
        if knob.startswith(("HANABI_", "XDG_")) or knob in (
                "MUSE_API_KEY", "DESK_MODELS_API_KEY",
                "STUDIO_BUTTERFLY_TOKEN"):
            env.pop(knob)
    env.update({
        "HOME": str(home),
        "HANABI_CONFIG": str(home / "no-such-config.json"),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_BACKEND": "mock",
        "HANABI_BUTTERFLY_URL": butterfly_url,
        "HANABI_E2E_WINDOWED": "1",
        "HANABI_MOCK_NOW": "1781524800",
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-butterfly-%d-1" % os.getpid(),
        "TZ": "UTC",
    })
    sidecar = Sidecar(log, out / (name + ".png"))
    with open(log, "wb") as handle:
        process = subprocess.Popen(
            [str(exe), "--e2e", str(script)], cwd=ROOT, env=env,
            stdout=handle, stderr=subprocess.STDOUT)
        sidecar.start()
        try:
            code = process.wait(timeout=240)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            code = -1
        time.sleep(0.3)
        sidecar.done.set()
        sidecar.join(timeout=5)
    text = log.read_text(errors="replace")
    for line in text.splitlines():
        if "E2E ERROR" in line or "E2E FAIL" in line:
            print("  " + line)
    require(not any(secret in text for secret in SECRETS),
            "a key or the studio token reached %s's log" % name)
    if code != 0:
        print("\n".join(text.splitlines()[-50:]))
        raise ProofError("%s failed with %s; log at %s" % (name, code, log))
    print("  %s: pass" % name)
    return sidecar.shots


def seed_home(work, name, script):
    home = work / name
    held = home / "Library" / "Application Support" / "hanabi"
    held.mkdir(parents=True)
    found = re.search(r"^# settings:[ \t]*(.*)$", script.read_text(), re.M)
    require(found, "%s carries no settings line" % script.name)
    (held / "settings.json").write_text(found.group(1) + "\n")
    return home, held


def write_provider(providers, row):
    providers.mkdir(parents=True, exist_ok=True)
    path = providers / (row["id"] + ".json")
    path.write_text(json.dumps(row, indent=2) + "\n")
    return path


def unix_health(path):
    """Health over the local Butterfly's Unix socket, not its port."""

    class Connection(http.client.HTTPConnection):
        def connect(self):
            self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.sock.settimeout(self.timeout)
            self.sock.connect(str(path))

    connection = Connection("localhost", timeout=5)
    try:
        connection.request("GET", "/api/butterfly/health")
        answer = connection.getresponse()
        return answer.status, json.loads(answer.read())
    finally:
        connection.close()


def check_server(server, key, model, prompt, label):
    posts = server.posts()
    require(len(posts) == 1,
            "the %s server saw %d completions requests, not one"
            % (label, len(posts)))
    for request in server.seen():
        require(request["auth"] == "Bearer " + key,
                "a request to the %s server didn't carry the key "
                "Butterfly should have injected" % label)
    body = posts[0]["body"]
    require(body.get("stream") is True and body.get("model") == model
            and len(body.get("messages", [])) == 1
            and prompt in body["messages"][0].get("content", "")
            and "hanabi_chat" not in body,
            "the %s completions request wasn't the published shape" % label)


def keep_frame(source, out, name):
    made = Path("/tmp/hanabi_butterfly_%s.png" % source)
    if made.is_file() and made.stat().st_size > 10000:
        shutil.move(str(made), out / (name + "-frame.png"))
        return out / (name + "-frame.png")
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "butterfly-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe), Path(args.out)
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build uitest-build" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    for name in ("federated", "connect_service", "connected"):
        Path("/tmp/hanabi_butterfly_%s.png" % name).unlink(missing_ok=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-bfly.", dir="/tmp"))
    servers, butterflies = [], []
    frames, window_shots = {}, {}
    try:
        desk_server = CompletionsServer("desk-small", GARDEN)
        studio_server = CompletionsServer("studio-large", SOURDOUGH)
        servers += [desk_server, studio_server]

        # The studio first, because the local providers folder points at
        # the port it really bound. Its key lives in a file and its own
        # bearer token in its environment, the way a headless box across
        # a private network would hold them.
        studio_providers = work / "studio-providers"
        key_file = work / "studio.key"
        key_file.write_text(STUDIO_KEY + "\n")
        key_file.chmod(0o600)
        write_provider(studio_providers, {
            "id": "ollama", "name": "Ollama", "kind": "openai_compat",
            "base_url": studio_server.url,
            "api_key_file": str(key_file),
            "model": "studio-large", "models": ["studio-large"],
        })
        studio = ButterflyProcess(
            work, "studio", studio_providers, out,
            extra_env={"HANABI_BUTTERFLY_TOKEN": STUDIO_TOKEN})
        butterflies.append(studio)

        local_providers = work / "local-providers"
        write_provider(local_providers, {
            "id": "desk", "name": "Desk models", "kind": "openai_compat",
            "base_url": desk_server.url,
            "api_key_env": "DESK_MODELS_API_KEY",
            "model": "desk-small", "models": ["desk-small"],
        })
        write_provider(local_providers, {
            "id": "studio", "name": "Studio", "kind": "butterfly_remote",
            "url": studio.url, "token_env": "STUDIO_BUTTERFLY_TOKEN",
        })
        socket_path = work / "butterfly.sock"
        local = ButterflyProcess(
            work, "desk", local_providers, out, socket_path=socket_path,
            extra_env={"DESK_MODELS_API_KEY": DESK_KEY,
                       "STUDIO_BUTTERFLY_TOKEN": STUDIO_TOKEN})
        butterflies.append(local)
        print("=== butterfly proof: desk at %s, studio at %s ==="
              % (local.url, studio.url))

        status, health = unix_health(socket_path)
        require(status == 200 and health.get("ok")
                and health.get("providers") == 2,
                "the Unix socket didn't serve the same health as the port")
        with urllib.request.urlopen(
                local.url + "/api/butterfly/settings?butterfly=1",
                timeout=5) as answer:
            discovery_text = answer.read().decode()
        discovery = json.loads(discovery_text)
        rows = {r["id"]: r for r in discovery.get("chat_providers", [])}
        require(set(rows) == {"desk", "studio--ollama"}
                and rows["studio--ollama"]["name"] == "Studio · Ollama"
                and all(r["base_url"] == "%s/p/%s/v1" % (local.url, r["id"])
                        for r in rows.values())
                and not any(secret in discovery_text for secret in SECRETS),
                "discovery didn't fold the studio in under local addresses, "
                "or it carried a secret")
        print("  socket and port agree; discovery folds the studio in "
              "as studio--ollama, with no key in it")

        federated = ROOT / "tests/restart/butterfly_federated.e2e"
        home, held = seed_home(work, "home", federated)
        shots = run_window(exe, federated, home, local.url, out,
                           "01-federated")
        window_shots.update(shots)
        frames["01-federated"] = keep_frame("federated", out, "01-federated")

        check_server(desk_server, DESK_KEY, "desk-small",
                     "vegetable garden", "desk")
        check_server(studio_server, STUDIO_KEY, "studio-large",
                     "sourdough", "studio")
        print("  one streamed request each, and each server saw only "
              "its own bearer key")

        store = held / "chat-providers"
        desk_chat = json.loads((store / "desk" / "c1.json").read_text())
        studio_chat = json.loads(
            (store / "studio--ollama" / "c1.json").read_text())
        require(len(desk_chat["messages"]) == 2
                and len(studio_chat["messages"]) == 2
                and "balcony garden" in desk_chat["messages"][1]["text"]
                and desk_chat["model"] == "desk-small"
                and "dense sourdough" in studio_chat["messages"][1]["text"].lower()
                and studio_chat["model"] == "studio-large",
                "the chat store doesn't hold the two chats the window showed")
        layout = (held / "layout-document.json").read_text()
        require("cp4_desk_c1" in layout
                and "cp14_studio--ollama_c1" in layout
                and not any(word in layout for word in
                            ("127.0.0.1", "http", "balcony", "sourdough")),
                "the layout stored more than the two chat ids")
        # The whole home, not just the files this script thought of: a
        # cache or a draft holding a key would be the same failure in a
        # place nobody remembered to look.
        for path in home.rglob("*"):
            if path.is_file():
                held_bytes = path.read_bytes()
                require(not any(secret.encode() in held_bytes
                                for secret in SECRETS),
                        "a secret landed in the app's home: %s" % path.name)
                if store in path.parents:
                    require(b"127.0.0.1" not in held_bytes,
                            "the chat store kept an address: %s" % path.name)
        print("  the store holds both chats; no key, token or service "
              "address reached the app's home")

        for butterfly in butterflies:
            butterfly.stop()
        butterflies = []

        # Onboarding gets its own Butterfly and home, because the sheet
        # has to start from no services at all. The server behind it
        # needs no key, the way a model server on this Mac usually
        # doesn't, and nothing secret may appear in the file Save writes.
        local_server = CompletionsServer("local-small", LOCAL)
        servers.append(local_server)
        fresh_providers = work / "fresh-providers"
        fresh_providers.mkdir()
        fresh = ButterflyProcess(work, "fresh", fresh_providers, out)
        butterflies.append(fresh)
        source = ROOT / "tests/restart/butterfly_connect_service.e2e"
        connect = work / source.name
        connect.write_text(source.read_text()
                           .replace("@LOCAL_SERVER_URL@", local_server.url)
                           .replace("@LOCAL_SERVER_MODEL@", "local-small"))
        fresh_home, _ = seed_home(work, "fresh-home", connect)
        shots = run_window(exe, connect, fresh_home, fresh.url, out,
                           "02-connect-service")
        window_shots.update(shots)
        frames["02-connect-service"] = keep_frame(
            "connect_service", out, "02-connect-service")
        frames["03-connected"] = keep_frame("connected", out, "03-connected")

        saved = fresh_providers / "local-models.json"
        require(saved.is_file(), "Save didn't write local-models.json")
        require(stat.S_IMODE(saved.stat().st_mode) == 0o600,
                "the saved provider file isn't 0600")
        row = json.loads(saved.read_text())
        require(row == {"id": "local-models", "name": "Local Models",
                        "kind": "openai_compat",
                        "base_url": local_server.url, "model": "local-small"},
                "the saved provider file isn't exactly the service the "
                "sheet described, with no secret in it: %r" % row)
        require([r["method"] for r in local_server.seen()] == ["GET"]
                and local_server.seen()[0]["path"] == "/v1/models"
                and local_server.seen()[0]["auth"] == "",
                "Test Connection didn't ask the server what it serves, "
                "and only that")
        print("  local-models.json landed at 0600 with no secret in it; "
              "the test was one models request")

        for name, shot in sorted(window_shots.items()):
            print("  window %s: %s" % (name, shot if shot else
                  "not captured (locked screen, or no Screen Recording "
                  "grant for this shell)"))
        for name, frame in sorted(frames.items()):
            print("  frame %s: %s" % (name, frame or "not captured"))
        print("butterfly proof: federation, keys and onboarding passed; "
              "logs in %s" % out)
        return 0
    except ProofError as error:
        print("butterfly proof: %s" % error)
        return 1
    finally:
        for butterfly in butterflies:
            butterfly.stop()
        for server in servers:
            server.server.shutdown()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
