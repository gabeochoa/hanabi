#!/usr/bin/env python3
"""`make muse-web`, end to end, without anybody's real account.

    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 4 /usr/bin/python3 scripts/muse_bridge_proof.py

Nobody can run a proof against their own signed-in Muse in a test suite,
and nobody should. So this script stands up a small site that calls its
parts what the live page calls them -- the same composer, thread row,
message, stop button and side-chat attributes scripts/muse_bridge.py
reads -- and then it stops faking anything. A real Chrome opens it in a
scratch profile, the real setup imports its sidebar and starts the real
bridge, completions type into the real composer and stream the rendered
reply back, and finally Hanabi itself opens an imported chat under MUSE,
sends a follow-up from its own composer, and photographs the native pane.

What it checks, because a picture can't say any of it:

  * the import lands the main chat and both side chats in Hanabi's store,
    whether a row carried a link or only answered a click;
  * a new Hanabi chat becomes a new side chat, its follow-up returns to
    that same thread, and an imported chat's follow-up returns to the
    thread it came from -- each time typing only the newest message,
    because the site already holds the rest;
  * two chats that say identical words stay two conversations;
  * the stream arrives in pieces, a web page's Origin is refused, and the
    window Hanabi draws holds zero web views.

The one thing it can't prove is the live site's current mood. The fixture
mirrors the attributes checked against muse.ai when the bridge was
written, and the signed-out check is separate: in a throwaway profile the
real site renders a sign-in form with no composer at all, which is what
makes the composer a trustworthy sign-in test.
"""

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import muse_bridge  # noqa: E402
import run_muse  # noqa: E402

GARDEN = "11111111-3333-4444-5555-666666666666"
BREAD = "22222222-3333-4444-5555-666666666666"
SLOW = "33333333-3333-4444-5555-666666666666"

THREADS = {
    "main": {"title": "Main chat", "messages": [
        ("user", "Remind me what I settled on for Saturday"),
        ("assistant", "The farmers market first, then the balcony. You "
                      "wanted the tomatoes in before the afternoon heat."),
    ]},
    GARDEN: {"title": "Balcony garden plan", "messages": [
        ("user", "Help me plan a small vegetable garden for a sunny "
                 "Seattle balcony"),
        ("assistant", "## A balcony garden that earns its space\n\n"
                      "Six hours of sun is plenty for the crops that taste "
                      "best picked minutes before dinner. Start with three "
                      "containers rather than a whole railing.\n\n"
                      "- **Cherry tomatoes** in the deepest pot, staked "
                      "before they ask for it\n"
                      "- **Cut-and-come-again lettuce**, resown every three "
                      "weeks\n"
                      "- **Herbs together**, basil nearest the door\n\n"
                      "Seattle July does most of the work for you. Your job "
                      "is steady water."),
    ]},
    BREAD: {"title": "Dense sourdough", "messages": [
        ("user", "My sourdough keeps coming out dense. What should I "
                 "change first?"),
        ("assistant", "## Fix the proof before the recipe\n\n"
                      "Dense sourdough is almost always a fermentation "
                      "problem wearing a recipe costume. Check the starter "
                      "first: it should double within six hours of feeding."),
    ]},
    # A chat whose transcript never arrives. It still belongs in the
    # sidebar, with its title and its thread address.
    SLOW: {"title": "Train trip notes", "messages": []},
}
SENT = []  # (thread, words the bridge actually typed)
LOCK = threading.Lock()
SERIAL = [0]


def reply_for(prompt):
    low = prompt.lower()
    if "feed" in low or "fertil" in low:
        return ("### Feed the tomatoes, go easy on the lettuce\n\n"
                "Tomatoes in a pot run out of food by midsummer, so give "
                "them a diluted tomato feed every two weeks once the first "
                "fruit sets.\n\n"
                "The lettuce wants almost none of that. Rich soil makes it "
                "bolt, and bitter leaves are the sign you've overdone it. "
                "Compost at sowing is enough for the whole season.")
    if "water" in low:
        return ("### Water deeply, then wait\n\n"
                "In July, soak each pot until water runs from the drainage "
                "holes, then leave it until the top inch feels dry.\n\n"
                "That usually means every morning for the tomatoes and "
                "every other day for the herbs.")
    if "sourdough" in low or "starter" in low:
        return ("### Feed it twice before you bake\n\n"
                "A starter that hasn't doubled isn't ready, whatever the "
                "clock says.\n\n"
                "Warmth matters more than the flour you pick.")
    return ("### Here's a plan that fits the day\n\n"
            "Start with the thing that has a closing time, and leave the "
            "open-ended part for after lunch.\n\n"
            "That way a slow morning costs you the optional stop rather "
            "than the one you actually cared about.")


PAGE = """<!doctype html><meta charset=utf-8><title>Muse</title>
<style>body{font-family:sans-serif;display:flex}nav{width:220px}
[data-testid=hatch-thread-row]{padding:8px;cursor:pointer}
[data-message-item]{white-space:pre-wrap;margin:12px}
[data-lexical-editor]{min-height:40px;border:1px solid #999;padding:8px}</style>
<div data-hatch-shell-hydration-state="hydrating"></div>
<nav id=side></nav><main>
<button id=chats>Chats</button>
<div role=log id=log></div>
<div data-hatch-composer-root>
  <div data-lexical-editor="true" contenteditable="true"></div>
  <div data-hatch-composer-action-slot><button id=send>Send</button></div>
</div></main>
<script>
const state = %s;
const side = document.getElementById('side');
// The live page's shape at ordinary widths: a shell that hydrates after
// its composer appears, and no chat list in the document at all until
// somebody presses "Chats" -- after which the drawer opens empty and its
// rows arrive a beat later. A fixture with a friendly always-open
// sidebar is exactly how the first version shipped finding zero chats.
setTimeout(() => document.querySelector('[data-hatch-shell-hydration-state]')
  .dataset.hatchShellHydrationState = 'hydrated', 1500);
document.getElementById('chats').onclick = () => {
  if (side.children.length) return;
  setTimeout(() => {
    const fresh = document.createElement('button');
    fresh.setAttribute('aria-label', 'New side chat');
    fresh.textContent = 'New side chat';
    fresh.onclick = async () => {
      const r = await fetch('/__new', {method: 'POST'}).then((x) => x.json());
      location.href = '/thread/' + r.id;
    };
    side.append(fresh);
    for (const row of state.rows) {
      const el = document.createElement('div');
      el.dataset.testid = 'hatch-thread-row';
      if (row.href) { const a = document.createElement('a');
        a.href = row.href; a.textContent = row.title; el.append(a);
      } else { el.textContent = row.title;
        el.onclick = () => { location.href = row.go; }; }
      const when = document.createElement('div');
      when.textContent = '2:21 pm';
      el.append(when);
      side.append(el);
    }
  }, 900);
};
const log = document.getElementById('log');
function show(role, text) {
  const el = document.createElement('div');
  el.dataset.messageItem = ''; el.dataset.messageRole = role;
  el.textContent = (role === 'user' ? 'You: ' : 'Assistant message: ') + text;
  log.append(el); return el;
}
for (const m of state.messages) show(m[0], m[1]);
const editor = document.querySelector('[data-lexical-editor]');
async function send() {
  const text = editor.innerText.trim();
  if (!text) return;
  editor.textContent = '';
  show('user', text);
  const stop = document.createElement('button');
  stop.dataset.testid = 'hatch-composer-stop-button';
  stop.textContent = 'Stop';
  document.querySelector('[data-hatch-composer-root]').append(stop);
  const r = await fetch('/__send', {method: 'POST',
    headers: {'content-type': 'application/json'},
    body: JSON.stringify({thread: state.thread, text})}).then((x) => x.json());
  const el = show('assistant', '');
  // Reveal the reply in pieces with real pauses. A reply that arrived in
  // one write wouldn't prove the bridge streams anything.
  const cuts = [0.35, 0.7, 1];
  for (const cut of cuts) {
    await new Promise((go) => setTimeout(go, 1500));
    el.textContent = 'Assistant message: ' + r.reply.slice(0, Math.floor(r.reply.length * cut));
  }
  stop.remove();
}
editor.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' && !e.shiftKey) { e.preventDefault(); send(); }
});
document.getElementById('send').onclick = send;
</script>"""


class Site(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def _send(self, body, kind="application/json"):
        body = body.encode() if isinstance(body, str) else body
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/__state":
            with LOCK:
                self._send(json.dumps({"sent": SENT}))
            return
        thread = "main"
        if self.path.startswith("/thread/"):
            thread = self.path.split("/")[2]
        with LOCK:
            held = THREADS.get(thread)
            if held is None:
                self.send_response(404)
                self.end_headers()
                return
            rows = [{"title": "Main chat", "go": "/"},
                    {"title": THREADS[GARDEN]["title"],
                     "href": "/thread/" + GARDEN},
                    {"title": THREADS[BREAD]["title"],
                     "go": "/thread/" + BREAD},
                    {"title": THREADS[SLOW]["title"],
                     "href": "/thread/" + SLOW}]
            rows += [{"title": t["title"], "go": "/thread/" + key}
                     for key, t in THREADS.items()
                     if key not in ("main", GARDEN, BREAD, SLOW)]
            state = {"thread": thread, "rows": rows,
                     "messages": [list(m) for m in held["messages"]]}
        self._send(PAGE % json.dumps(state), "text/html; charset=utf-8")

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        body = json.loads(self.rfile.read(length) or b"{}")
        with LOCK:
            if self.path == "/__new":
                SERIAL[0] += 1
                ident = "99999999-3333-4444-5555-%012d" % SERIAL[0]
                THREADS[ident] = {"title": "New side chat", "messages": []}
                self._send(json.dumps({"id": ident}))
            else:
                thread = body["thread"]
                SENT.append((thread, body["text"]))
                reply = reply_for(body["text"])
                THREADS[thread]["messages"] += [
                    ("user", body["text"]), ("assistant", reply)]
                if THREADS[thread]["title"] == "New side chat":
                    THREADS[thread]["title"] = body["text"][:40]
                self._send(json.dumps({"reply": reply}))


SITE = ""


def sent():
    return json.loads(urllib.request.urlopen(SITE + "__state", timeout=5).read())["sent"]


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def ask(config, chat, messages):
    """One streaming completion, read the way Hanabi reads it."""
    request = urllib.request.Request(
        config.base_url + "/chat/completions",
        data=json.dumps({"model": "muse-spark", "stream": True,
                         "hanabi_chat": chat, "messages": messages}).encode(),
        headers={"Content-Type": "application/json"})
    pieces = []
    with urllib.request.urlopen(request, timeout=120) as answer:
        for line in answer:
            line = line.decode().strip()
            if not line.startswith("data: ") or line == "data: [DONE]":
                continue
            frame = json.loads(line[6:])
            if "error" in frame:
                raise AssertionError("the bridge refused: %s" % frame["error"])
            piece = frame["choices"][0]["delta"].get("content") or ""
            if piece:
                pieces.append(piece)
    return pieces


def turn(role, text):
    return {"role": role, "content": text}


def check(condition, said):
    if not condition:
        raise AssertionError(said)
    print("  %s" % said)


def app_phase(exe, home, settings, config, out):
    held = home / "Library" / "Application Support" / "hanabi"
    held.mkdir(parents=True, exist_ok=True)
    chat = "cp4_muse_muse-" + GARDEN
    (held / "settings.json").write_text(json.dumps({
        "window_width": 1500, "window_height": 900,
        "open_tabs": [chat], "active_tab": chat, "theme": "dark",
        "visual_migration": 1, "session_grouping": "status",
        "collapsed_sections": ["needs_you", "recent", "archived"]}) + "\n")
    script = out / "muse.e2e"
    script.write_text(
        "wait_wall 3\n"
        'expect_text "MUSE"\n'
        'expect_text_drawn "A balcony garden that earns its space" within=600\n'
        "expect_web_mounts 0 within=180\n"
        "click_ui composer_reply_input\n"
        'type "How often should I feed the tomatoes once fruit sets?"\n'
        "key ENTER\n"
        'expect_text_drawn "Feed the tomatoes, go easy on the lettuce" within=900\n'
        'expect_text_drawn "Compost at sowing is enough" within=900\n'
        "wait_wall 3\n"
        "expect_web_mounts 0 within=180\n"
        "mouse_move 750 860\n"
        "wait_frames 30\n"
        "screenshot %s\n" % (out / "hanabi.png"))
    env = dict(os.environ)
    for knob in list(env):
        if knob.startswith(("HANABI_", "XDG_")) or knob == "MUSE_API_KEY":
            env.pop(knob)
    env.update({"HOME": str(home), "HANABI_SETTINGS_JSON": str(settings),
                "HANABI_CONFIG": str(home / "no-such-config.json"),
                "HANABI_CACHE_DIR": str(home / "cache"),
                "HANABI_TOKEN_FILE": str(home / "token.json"),
                "HANABI_BACKEND": "mock", "HANABI_MOCK_NOW": "1781524800",
                "HANABI_PASTEBOARD_NAME": "hanabi-muse-proof-%d" % os.getpid(),
                "TZ": "UTC"})
    log = out / "hanabi.log"
    with open(log, "wb") as handle:
        done = subprocess.run([str(exe), "--e2e", str(script)], cwd=ROOT,
                              env=env, stdout=handle,
                              stderr=subprocess.STDOUT, timeout=300)
    if done.returncode != 0:
        text = log.read_text(errors="replace").splitlines()
        print("\n".join(text[-60:]))
        raise AssertionError("Hanabi's own run failed; log at %s" % log)
    check((out / "hanabi.png").is_file(),
          "Hanabi drew the imported chat natively and photographed it")
    store = json.loads((config.store_dir() / "muse"
                        / ("muse-%s.json" % GARDEN)).read_text())
    check("Feed the tomatoes" in store["messages"][-1]["text"],
          "the follow-up Hanabi sent is in its store")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output/dev/hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output/muse-bridge-proof"))
    parser.add_argument("--no-app", action="store_true",
                        help="stop at the bridge, for a machine with no build")
    args = parser.parse_args()
    out = Path(args.out)
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    if not args.no_app and not os.access(args.exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % args.exe, file=sys.stderr)
        return 2

    # The site runs in its own process. Chrome on a Mac won't load a page
    # from a listener held by the very process that launched it, which is
    # a fine thing for a proof to route around and a confusing one to
    # rediscover.
    global SITE
    site_port = free_port()
    SITE = "http://127.0.0.1:%d/" % site_port
    site = subprocess.Popen([sys.executable, __file__, "--site",
                             str(site_port)])
    for _ in range(50):
        try:
            urllib.request.urlopen(SITE + "__state", timeout=2).read()
            break
        except OSError:
            time.sleep(0.2)
    work = Path(tempfile.mkdtemp(prefix="hanabi-muse-proof.", dir="/tmp"))
    home = work / "home"
    home.mkdir()
    settings = work / ".settings.json"
    # A row from an older setup, pointed somewhere that doesn't answer.
    # The turnkey command has to fix it rather than respect it.
    settings.write_text(json.dumps({"chat_providers": [{
        "id": "muse", "name": "Muse", "kind": "openai_compat",
        "base_url": "http://127.0.0.1:8000/v1",
        "api_key_env": "MUSE_API_KEY", "model": "muse-spark"}]}, indent=2))
    # Chrome keeps the reader's real HOME even though every path it
    # touches is scratch: a Mac's Chrome launched under a made-up home
    # opens its window and then never loads a page.
    os.environ.update({
        "HANABI_SETTINGS_JSON": str(settings),
        "HANABI_MUSE_CONFIG_DIR": str(home / ".config" / "hanabi"),
        "HANABI_CHAT_PROVIDER_DIR": str(home / "Library" / "Application "
                                        "Support" / "hanabi" / "chat-providers"),
        "HANABI_MUSE_SITE_URL": SITE,
        "HANABI_MUSE_CDP_PORT": str(free_port()),
        "HANABI_MUSE_BRIDGE_PORT": str(free_port()),
    })
    config = muse_bridge.Config()
    # The fixture is already signed in, so Chrome runs headless the way a
    # second `make muse-web` does. The visible first-run window is the same
    # code with one flag fewer, and it waits for a person, which a proof
    # hasn't got.
    config.config_dir.mkdir(parents=True, exist_ok=True)
    config.signed_in_marker.touch()
    chrome = bridge = None
    try:
        print("=== muse proof: real Chrome, real bridge, scratch home ===")
        chrome, bridge = run_muse.setup(config)
        row = json.loads(settings.read_text())["chat_providers"][0]
        check(row["base_url"] == config.base_url and row["send_chat_id"],
              "the stale settings row now points at the bridge")
        store = {p.stem: json.loads(p.read_text())
                 for p in (config.store_dir() / "muse").glob("*.json")}
        check(set(store) == {"muse-main", "muse-" + GARDEN, "muse-" + BREAD, "muse-" + SLOW},
              "every row landed, including the chat whose transcript never loaded")
        check(store["muse-" + GARDEN]["title"] == "Balcony garden plan"
              and "earns its space" in store["muse-" + GARDEN]["messages"][1]["text"],
              "an imported chat kept its title and its transcript")
        check(muse_bridge.sync(config) == (4, 0),
              "a second import finds the same chats and rewrites none of them")
        models = json.loads(urllib.request.urlopen(
            config.base_url + "/models", timeout=5).read())
        check(models["data"][0]["id"] == "muse-spark", "/v1/models answers")
        refused = urllib.request.Request(
            config.base_url + "/models",
            headers={"Origin": "https://example.com"})
        try:
            urllib.request.urlopen(refused, timeout=5)
            raise AssertionError("a web page's Origin wasn't refused")
        except urllib.error.HTTPError as error:
            check(error.code == 403, "a web page's Origin is refused")

        first = "Plan my Saturday so the market comes first"
        pieces = ask(config, "c1", [turn("user", first)])
        reply = "".join(pieces)
        check(len(pieces) >= 2 and "closing time" in reply,
              "a new chat streamed its reply in %d pieces" % len(pieces))
        new_thread = sent()[-1][0]
        check(new_thread not in ("main", GARDEN, BREAD),
              "the new Hanabi chat became a new side chat")

        pieces = ask(config, "c1", [turn("user", first),
                                    turn("assistant", reply),
                                    turn("user", "And how often should I "
                                                 "water it in July?")])
        check(sent()[-1][0] == new_thread
              and sent()[-1][1].startswith("And how often")
              and first not in sent()[-1][1],
              "its follow-up returned to that thread with only the new words")

        garden = store["muse-" + GARDEN]["messages"]
        ask(config, "muse-" + GARDEN,
            [turn(m["role"], m["text"]) for m in garden]
            + [turn("user", "How often should I water it in July?")])
        check(sent()[-1][0] == GARDEN, "an imported chat answers in its own thread")

        for chat in ("c2", "c3"):
            ask(config, chat, [turn("user", "Hello there")])
        check(sent()[-1][0] != sent()[-2][0],
              "two chats saying identical words stayed two conversations")

        if not args.no_app:
            app_phase(args.exe, home, settings, config, out)
            check(sent()[-1][0] == GARDEN
                  and "feed the tomatoes" in sent()[-1][1],
                  "Hanabi's own composer sent into the imported thread")
        print("muse proof: everything passed; pictures and logs in %s" % out)
        return 0
    except AssertionError as error:
        print("muse proof: %s" % error, file=sys.stderr)
        return 1
    finally:
        run_muse.stop(bridge)
        run_muse.stop(chrome)
        site.terminate()
        time.sleep(0.3)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--site"]:
        ThreadingHTTPServer(("127.0.0.1", int(sys.argv[2])), Site).serve_forever()
    sys.exit(main())
