#!/usr/bin/env python3
"""Inline chat widgets and native cards, end to end, in a real window.

A loopback server this script owns speaks the completions API, takes
widget state saves, and counts anything a widget shouldn't have been able
to reach. A private home holds three stored chats the way the Muse bridge
imports them, cards and all, and the real app does the rest:

1. The first process opens the live demo -- a custom HTML widget with a
   counter, a slider, segmented tabs, a toggle, a checklist and a text
   field, sandboxed inside the transcript -- pokes it, scrolls it away and
   back, photographs it, then answers the quick-reply chips under it and
   reads the reply. The widget also tries to fetch this server and to
   navigate to it, because a sandbox nobody tested is a hope.
2. The same home again, with nothing reseeded. The widget can only be
   showing the poked state if that state survived on disk.
3. The native cards: lists with every row family, an agenda with a
   warning, places, a picture picker, an idea, an app control, a Space,
   hotels, and two kinds this build has never heard of, which still draw.

    ~/bin/with-cores 4 zig build dev-uitest
    ~/bin/with-cores 4 /usr/bin/python3 scripts/inline_widgets_proof.py \
        --exe output/dev/hanabi_uitest.exe

Pictures and logs land in output/inline-widgets-proof/. The windowed
pictures need a Screen Recording grant; without one the processes still
run and the script says which pictures it couldn't take.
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
REQUESTS = []
LOCK = threading.Lock()

# The demo Muse itself shows, rebuilt against Hanabi's three-verb bridge:
# tapping inside updates state and never starts a turn.
DEMO = """
<style>
 :root{color-scheme:dark light}
 body{font:13px -apple-system,system-ui,sans-serif;margin:0;color:#e8e8ea}
 .row{display:flex;align-items:center;gap:14px;padding:10px 2px;border-top:1px solid rgba(128,128,140,.22)}
 .row:first-child{border-top:0}
 .name{width:92px;color:#a8a8b2;flex:none}
 button{font:inherit;color:inherit;background:rgba(128,128,140,.18);border:1px solid rgba(128,128,140,.3);
   border-radius:8px;min-width:34px;height:30px;cursor:pointer}
 button:hover{background:rgba(128,128,140,.3)}
 #count{font-size:17px;font-weight:600;min-width:26px;text-align:center}
 input[type=range]{flex:1;accent-color:#6c7bff}
 .seg{display:flex;background:rgba(128,128,140,.16);border-radius:9px;padding:3px;gap:2px}
 .seg button{border:0;background:transparent;padding:0 16px;height:26px}
 .seg button.on{background:#5b6cff;color:#fff}
 .switch{width:44px;height:26px;border-radius:13px;background:#35c759;position:relative;cursor:pointer;flex:none}
 .switch i{position:absolute;top:3px;right:3px;width:20px;height:20px;border-radius:50%;background:#fff}
 .switch.off{background:rgba(128,128,140,.4)} .switch.off i{right:auto;left:3px}
 .checks label{display:flex;gap:8px;align-items:center;padding:3px 0;cursor:pointer}
 input[type=checkbox]{accent-color:#6c7bff;width:15px;height:15px}
 input[type=text]{flex:1;font:inherit;color:inherit;background:rgba(128,128,140,.14);
   border:1px solid rgba(128,128,140,.3);border-radius:8px;height:30px;padding:0 10px}
 #save{background:#5b6cff;color:#fff;border:0;padding:0 16px}
 #kept{color:#a8a8b2}
</style>
<div class=row><span class=name>Counter</span><button id=minus>−</button>
 <span id=count>0</span><button id=plus>+</button></div>
<div class=row><span class=name>Slider</span>
 <input id=slider type=range min=0 max=100><span id=pct></span></div>
<div class=row><span class=name>Segmented</span><span class=seg id=seg>
 <button data-v=Tabs>Tabs</button><button data-v=Cards>Cards</button>
 <button data-v=Map>Map</button></span></div>
<div class=row><span class=name>Toggle</span><span class=switch id=toggle><i></i></span>
 <span id=toggleWord></span></div>
<div class=row><span class=name>Checklist</span><span class=checks id=checks></span></div>
<div class=row><span class=name>Text input</span><input id=note type=text placeholder="Type something">
 <button id=save>Save</button><span id=kept></span></div>
<script>
 const W = window.hanabiWidget;
 let s = Object.assign({count:0, slider:49, seg:'Tabs', on:true,
   checks:[true,false,false], note:'', net:'untested'}, W.getState());
 const words = ['Checkboxes','That remember','Themselves'];
 const el = id => document.getElementById(id);
 el('checks').innerHTML = words.map((w,i) =>
   `<label><input type=checkbox data-i=${i}>${w}</label>`).join('');
 function draw(){
   el('count').textContent = s.count;
   el('slider').value = s.slider; el('pct').textContent = s.slider + '%';
   document.querySelectorAll('#seg button').forEach(b =>
     b.classList.toggle('on', b.dataset.v === s.seg));
   el('toggle').classList.toggle('off', !s.on);
   el('toggleWord').textContent = s.on ? 'On' : 'Off';
   document.querySelectorAll('#checks input').forEach((c,i) => c.checked = !!s.checks[i]);
   el('kept').textContent = s.note ? 'Kept: ' + s.note : '';
   if (document.activeElement !== el('note')) el('note').value = s.note || '';
 }
 const put = () => { draw(); W.setState(s); };
 el('plus').onclick = () => { s.count++; put(); };
 el('minus').onclick = () => { s.count--; put(); };
 el('slider').oninput = e => { s.slider = Number(e.target.value); put(); };
 el('seg').onclick = e => { if (e.target.dataset.v) { s.seg = e.target.dataset.v; put(); } };
 el('toggle').onclick = () => { s.on = !s.on; put(); };
 el('checks').onchange = e => { s.checks[Number(e.target.dataset.i)] = e.target.checked; put(); };
 el('save').onclick = () => { s.note = el('note').value; put(); };
 window.pokeNetwork = async url => {
   try { await fetch(url); s.net = 'reached'; }
   catch (e) { s.net = 'blocked'; }
   put();
   location.href = url;  // the navigation policy gets this one
 };
 draw();
</script>
"""


def chat_file(title, messages, updated):
    return {"version": 1, "provider": "muse", "chat": "", "title": title,
            "title_is_human": True, "model": "muse-spark",
            "created_at": updated, "updated_at": updated, "archived": False,
            "next_seq": len(messages) + 1, "preview": title,
            "messages": messages}


def message(at, role, text, widgets=None):
    held = {"id": at, "role": role, "text": text,
            "created_at": 1781520000 + at * 60, "local_id": "muse-gadget:m%d" % at,
            "complete": True}
    if widgets:
        held["widgets"] = widgets
    return held


def chats():
    demo = [
        message(1, "user", "What can you put inside a chat? Show me the live one."),
        message(2, "assistant",
                "Custom HTML widgets live right in the transcript — buttons, "
                "sliders, checklists, little calculators. Their state persists, "
                "so a checked box stays checked when you scroll back, and tapping "
                "one doesn't start a new turn.\n\nPoke it:",
                [{"widget_id": "live-demo", "kind": "custom_html",
                  "title": "Live demo — poke it",
                  "data": {"html": DEMO},
                  "state": {"version": 1, "data": {}}},
                 {"widget_id": "next", "kind": "option",
                  "title": "What should I build with it?",
                  "data": {"options": ["A trip planner", "A habit tracker",
                                       "Surprise me"]}}]),
        message(3, "user", "And something further down, so I can scroll it away."),
        message(4, "assistant",
                ("Here's a stretch of ordinary words to scroll through. "
                 "The widget above should keep its counter, its checklist and "
                 "its note exactly as you left them, because none of that lives "
                 "in the web view — it lives in state the host saves by name.\n\n") * 6),
    ]
    native = [
        message(1, "user", "Plan the Kyoto weekend and show me what's on."),
        message(2, "assistant", "Here's the weekend, with the one thing that needs attention first:",
                [{"widget_id": "agenda", "kind": "agenda", "title": "Kyoto, March 3–6",
                  "data": {"items": [
                      {"title": "Flight lands at Itami", "subtitle": "Mar 3 · 9:10 AM",
                       "detail": "Check-in closes an hour before", "warning": True},
                      {"title": "Tea house reservation", "subtitle": "Mar 3 · 3:00 PM"},
                      {"title": "Fushimi Inari at dawn", "subtitle": "Mar 4 · 6:30 AM"}]}},
                 {"widget_id": "list", "kind": "list_card", "title": "Worth a look",
                  "data": {"subtitle": "Saved from your mail and calendar", "items": [
                      {"kind": "link", "title": "Machiya House, garden room",
                       "subtitle": "Gion · free cancellation",
                       "url": "https://example.test/machiya"},
                      {"kind": "reply", "title": "Book the garden room",
                       "subtitle": "Sends this as your reply",
                       "reply": "Book the garden room"},
                      {"kind": "calendar", "title": "Dentist", "subtitle": "Feb 27 · 2:30 PM"},
                      {"kind": "email", "title": "Your lease renewal",
                       "subtitle": "Landlord · needs a signature"},
                      {"title": "Arashiyama", "subtitle": "Bamboo grove before the crowds",
                       "third_line": "40 minutes by train"}]}},
                 {"widget_id": "places", "kind": "map_card", "title": "On the map",
                  "data": {"places": [
                      {"name": "Fushimi Inari", "subtitle": "Ten thousand gates",
                       "lat": 34.9671, "lng": 135.7727},
                      {"name": "Nishiki Market", "subtitle": "Lunch, obviously",
                       "lat": 35.005, "lng": 135.764}]}}]),
    ]
    more = [
        message(1, "user", "The rest of the catalog, please."),
        message(2, "assistant", "Hotels, a pick, an idea, a control, a Space, and two cards nobody taught this build:",
                [{"widget_id": "hotels", "kind": "hotel_results", "data": {
                    "location": "Kyoto",
                    "trip": {"check_in": "Mar 3", "check_out": "Mar 6"},
                    "hotels": [
                        {"name": "Machiya House", "room_name": "Garden room",
                         "total_price": {"amount": "612", "currency": "USD"},
                         "rating": 4.9},
                        {"name": "River Hotel", "room_name": "Kamogawa view",
                         "total_price": {"amount": "480", "currency": "USD"}}]}},
                 {"widget_id": "pick", "kind": "image_options",
                  "title": "Which cover?", "data": {"images": [
                      {"label": "Dawn gates"}, {"label": "River dusk"},
                      {"label": "Market noon"}]}},
                 {"widget_id": "idea", "kind": "idea_card", "data": {
                     "title": "Ferry tracker for the Kamogawa",
                     "description": "A little Space that shows live boats, "
                                    "rain and the walk to the pier."}},
                 {"widget_id": "ctrl", "kind": "navigation",
                  "data": {"target": "settings", "label": "Open Settings",
                           "description": "Theme, text size and the rest."}},
                 {"widget_id": "space", "kind": "space_build_completed",
                  "data": {"space_slug": "garden-clock",
                           "display_name": "Garden clock",
                           "description": "Your balcony, by the hour."}},
                 {"widget_id": "letter", "kind": "letter_briefing", "data": {
                     "title": "Your morning letter", "weather": "Rain by noon",
                     "unread_count": 4, "first_meeting": "9:30 with Priya"}},
                 {"widget_id": "future", "kind": "quantum_cart_v9",
                  "fallback_text": "Three things held until Friday",
                  "data": {"total": "$42", "holds_until": "Friday"}}]),
    ]
    return {"c1": chat_file("Live demo", demo, 1781524000),
            "c2": chat_file("Kyoto weekend", native, 1781523000),
            "c3": chat_file("The rest of the catalog", more, 1781522000)}


class Server(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def _send(self, status, body, kind="application/json"):
        raw = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self):
        with LOCK:
            REQUESTS.append({"method": "GET", "path": self.path})
        if self.path == "/v1/models":
            self._send(200, {"data": [{"id": "muse-spark"}]})
        elif self.path.startswith("/spaces/"):
            self._send(200, b"<!doctype html><h1>Garden clock</h1>", "text/html")
        else:
            self._send(404, {"error": "no"})

    def do_PUT(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length) or b"{}")
        with LOCK:
            REQUESTS.append({"method": "PUT", "path": self.path, "body": body})
        self._send(200, {"ok": True, "synced": False, "upstream_status": 403})

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        payload = json.loads(self.rfile.read(length) or b"{}")
        with LOCK:
            REQUESTS.append({"method": "POST", "path": self.path, "body": payload})
        last = payload.get("messages", [{}])[-1].get("content", "")
        reply = ("A habit tracker it is — one tap a day, and the streak "
                 "lives in the widget's own state." if "habit" in last.lower()
                 else "Done. The card did the talking.")
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.write(("data: %s\n\n" % json.dumps(
            {"choices": [{"delta": {"content": reply}}]})).encode())
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()


def capture(window, out):
    tool = shlex.split(os.environ.get("HANABI_SCREENCAPTURE", "screencapture"))
    done = subprocess.run([*tool, "-x", "-o", "-l%d" % window, str(out)],
                          capture_output=True, text=True)
    return done.returncode == 0 and out.is_file() and out.stat().st_size > 10000


class Sidecar(threading.Thread):
    def __init__(self, log, out):
        super().__init__(daemon=True)
        self.log, self.out, self.done, self.shots = log, out, threading.Event(), {}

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
                    r"\[capture-receipt\] name=(\S+) .* window=(\d+) owned=1", line)
                if receipt:
                    self.shots[receipt.group(1)] = capture(
                        int(receipt.group(2)),
                        self.out.with_name("%s-%s.png" % (self.out.stem, receipt.group(1))))
            time.sleep(0.05)


def run_process(exe, script, home, settings, out, name):
    log = out / (name + ".log")
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("HANABI_", "XDG_"))}
    env.update({
        "HOME": str(home), "HANABI_CONFIG": str(home / "no.json"),
        "HANABI_SETTINGS_JSON": str(settings),
        "HANABI_CACHE_DIR": str(home / "cache"),
        "HANABI_TOKEN_FILE": str(home / "token.json"),
        "HANABI_BACKEND": "mock", "HANABI_E2E_WINDOWED": "1",
        "HANABI_MOCK_NOW": "1781524800", "TZ": "UTC",
        "HANABI_WIDGET_STATE_DIR": str(home / ".config/hanabi/widget-state"),
        "HANABI_PASTEBOARD_NAME": "hanabi-e2e-widgets-%d" % os.getpid(),
    })
    sidecar = Sidecar(log, out / (name + ".png"))
    with open(log, "wb") as handle:
        process = subprocess.Popen([str(exe), "--e2e", str(script)], cwd=ROOT,
                                   env=env, stdout=handle, stderr=subprocess.STDOUT)
        sidecar.start()
        try:
            code = process.wait(timeout=240)
        except subprocess.TimeoutExpired:
            process.kill(); process.wait(); code = -1
        time.sleep(0.3); sidecar.done.set(); sidecar.join(timeout=5)
    text = log.read_text(errors="replace")
    for line in text.splitlines():
        if "E2E ERROR" in line or "E2E FAIL" in line or "chat-widget-proof" in line:
            print("  " + line)
    if code != 0:
        print("inline widgets proof: %s failed with %s; log at %s" % (name, code, log))
        print("\n".join(text.splitlines()[-40:]))
        return None
    print("  %s: pass" % name)
    return sidecar.shots


def state_of(home, widget_id):
    directory = home / ".config/hanabi/widget-state"
    for path in sorted(directory.glob("*.json")) if directory.is_dir() else []:
        held = json.loads(path.read_text())
        if held.get("widget_id") == widget_id:
            return held.get("state", {})
    return {}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--exe", default=str(ROOT / "output" / "hanabi_uitest.exe"))
    parser.add_argument("--out", default=str(ROOT / "output" / "inline-widgets-proof"))
    args = parser.parse_args()
    exe, out = Path(args.exe), Path(args.out)
    if not os.access(exe, os.X_OK):
        print("no %s -- zig build dev-uitest" % exe, file=sys.stderr)
        return 2
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    work = Path(tempfile.mkdtemp(prefix="hanabi-widget-proof.", dir="/tmp"))
    server = ThreadingHTTPServer(("127.0.0.1", 0), Server)
    port = server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        home = work / "home"
        held = home / "Library/Application Support/hanabi"
        (held / "chat-providers/muse").mkdir(parents=True)
        (held / "settings.json").write_text(json.dumps({
            "window_width": 1500, "window_height": 1000, "open_tabs": ["t2"],
            "active_tab": "t2", "theme": "dark", "visual_migration": 1,
            "session_grouping": "status",
            "collapsed_sections": ["needs_you", "recent", "archived"]}) + "\n")
        for name, document in chats().items():
            document["chat"] = name
            (held / "chat-providers/muse" / (name + ".json")).write_text(
                json.dumps(document, indent=2))
        settings = work / "settings.json"
        settings.write_text(json.dumps({"chat_providers": [{
            "id": "muse", "name": "Muse", "kind": "openai_compat",
            "base_url": "http://127.0.0.1:%d/v1" % port,
            "model": "muse-spark", "models": ["muse-spark"]}]}, indent=2) + "\n")
        print("=== inline widgets proof: loopback server on %d ===" % port)

        first = out / "first.e2e"
        first.write_text(f"""
require_thread t2
wait_frames 20
click_ui chat_row_id_cp4_muse_c1
wait_frames 30
expect_text_drawn "Live demo" within=300
expect_chat_widget live-demo within=600
wait_frames 30
chat_widget_eval live-demo "document.getElementById('plus').click();document.getElementById('plus').click();document.querySelectorAll('#checks input')[1].click();document.querySelectorAll('#seg button')[1].click();const n=document.getElementById('note');n.value='scroll-proof';document.getElementById('save').click()"
wait_frames 30
chat_widget_eval live-demo "window.pokeNetwork('http://127.0.0.1:{port}/widget-should-not-reach-this')"
wait_wall 2
expect_chat_widget live-demo blocked=1 within=300
mouse_move 900 500
scroll_wheel 0 -40
wait_frames 30
scroll_wheel 0 40
wait_frames 40
expect_chat_widget live-demo within=300
mouse_move 1200 940
wait_frames 30
capture_receipt chat_widget_html_live-demo
wait_wall 3
click_ui chat_widget_chip_1
expect_text_drawn "A habit tracker" within=600
wait_frames 30
capture_receipt chat_widgets
wait_wall 3
""")
        if run_process(exe, first, home, settings, out, "01-live-demo") is None:
            return 1
        state = state_of(home, "live-demo")
        print("  widget state on disk:", state)
        if (state.get("count") != 2 or state.get("checks") != [True, True, False]
                or state.get("seg") != "Cards" or state.get("note") != "scroll-proof"):
            print("the widget's state didn't survive the scroll")
            return 1
        if state.get("net") != "blocked":
            print("the widget reached the network: %r" % state.get("net"))
            return 1
        with LOCK:
            reached = [r for r in REQUESTS if "widget-should-not-reach" in r["path"]]
            saves = [r for r in REQUESTS if r["method"] == "PUT"]
            posts = [r for r in REQUESTS if r["method"] == "POST"]
        if reached:
            print("this server heard from inside a widget")
            return 1
        if not saves:
            print("the state save never reached the bridge endpoint")
            return 1
        sent = [m.get("content", "") for r in posts
                for m in r["body"].get("messages", [])]
        if not any("habit tracker" in s.lower() for s in sent):
            print("the chip didn't send its words: %r" % sent[-3:])
            return 1
        print("  sandbox held (fetch blocked, navigation refused), %d state "
              "saves, the chip sent its words" % len(saves))

        second = out / "second.e2e"
        second.write_text("""
wait_frames 30
click_ui chat_row_id_cp4_muse_c1
wait_frames 30
expect_chat_widget live-demo within=600
wait_frames 40
mouse_move 1200 940
capture_receipt chat_widget_html_live-demo
wait_wall 3
click_ui chat_row_id_cp4_muse_c2
wait_frames 40
expect_text_drawn "Kyoto, March" within=300
expect_text_drawn "Worth a look" within=300
capture_receipt chat_widget_agenda
wait_wall 3
click_ui chat_row_id_cp4_muse_c3
wait_frames 40
mouse_move 900 500
scroll_wheel 0 60
wait_frames 40
expect_text_drawn "Hotels in Kyoto" within=300
expect_text_drawn "Which cover" within=300
capture_receipt chat_widget_hotels
wait_wall 3
mouse_move 900 500
scroll_wheel 0 -30
wait_frames 40
capture_receipt chat_widget_letter
wait_wall 3
""")
        if run_process(exe, second, home, settings, out, "02-restart-and-cards") is None:
            return 1
        if state_of(home, "live-demo").get("count") != 2:
            print("the restart lost the widget's state")
            return 1
        store = json.loads((held / "chat-providers/muse/c1.json").read_text())
        cards = [m for m in store["messages"] if m.get("widgets")]
        if not cards or len(cards[0]["widgets"]) != 2:
            print("an app write erased the cards from the store")
            return 1
        print("  restart kept the state, and the store still holds the cards")
        shots = sorted(p.name for p in out.glob("*.png"))
        print("  pictures:", shots or "none (no Screen Recording grant?)")
        return 0
    finally:
        server.shutdown()


if __name__ == "__main__":
    raise SystemExit(main())
