#!/usr/bin/env python3
"""Count static visible Settings copy, one count per copy site in source.

Sources are fixed on purpose: the catalog, the Settings renderer, and the
memory page's own messages. Shortcuts_system.h is the Cmd+/ cheat sheet, not
Settings, and tables Settings merely reads (menus, chords, slash commands,
experiments, fonts, themes, models, backgrounds) belong to those surfaces.

Counted: listed pane/group/section/row/gap labels, buttons, options, hints,
status and empty states, placeholders, tooltips if any appear, native panel
titles, the toast, and the static fragments around dynamic values.
Not counted: dynamic values themselves, origin marks/legend, keywords and
pane summaries (palette search text), slugs/ids/keys/debug names, comments,
accessibility-only names, unlisted panes, and dead renderers (asserted dead).
A word is a whitespace token holding a letter or digit after printf
conversions come out, so "Cmd+Q" and "10pm-8am" are one, "100 MB" is two,
and "%", "·", "—" are none. Plurals and state variants each count: they are
separate sites a copy edit has to touch.
"""
import re, sys
from pathlib import Path

ROOT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(".")
DEAD = ("render_theme_row", "render_footnote")
EXCLUDED_CALLS = ("with_debug_name", "set_name", "getenv", "fprintf")
VISIBLE_LOWER = {"linked", "on", "off"}  # one-word lowercase copy, vs ids

def strip_comments(s):
    out, i, n, state = [], 0, len(s), None
    while i < n:
        c = s[i]
        if state:
            out.append(c)
            if c == "\\" and i + 1 < n: out.append(s[i+1]); i += 2; continue
            if c == state: state = None
            i += 1; continue
        if c in "\"'": state = c; out.append(c); i += 1; continue
        if s[i:i+2] in ("//", "/*"):
            end = s.find("\n", i) if s[i+1] == "/" else s.find("*/", i)
            end = n if end < 0 else end + (0 if s[i+1] == "/" else 2)
            out.append("".join("\n" if ch == "\n" else " " for ch in s[i:end])); i = end; continue
        out.append(c); i += 1
    return "".join(out)

def mask_strings(s):
    return re.sub(r'"(?:\\.|[^"\\])*"', lambda m: '"' + " "*(len(m.group())-2) + '"', s)

def decode(raw):
    b, i = bytearray(), 0
    mp = {'n':10,'t':9,'r':13,'\\':92,'"':34,"'":39,'0':0}
    while i < len(raw):
        if raw[i] == "\\" and i+1 < len(raw):
            e = raw[i+1]
            if e == "x":  # sources write UTF-8 bytes, two hex digits each
                b.append(int(raw[i+2:i+4], 16)); i += 4; continue
            if e == "u": b += chr(int(raw[i+2:i+6],16)).encode(); i += 6; continue
            b.append(mp.get(e, ord(e))); i += 2; continue
        b += raw[i].encode(); i += 1
    return b.decode("utf-8", "replace")

LITERAL = re.compile(r'"((?:\\.|[^"\\])*)"(?:\s*"(?:\\.|[^"\\])*")*')  # adjacent = one site
def literals(s):
    for m in LITERAL.finditer(s):
        parts = re.findall(r'"((?:\\.|[^"\\])*)"', m.group())
        yield m.start(), m.end(), "".join(decode(p) for p in parts)

def words(s):
    s = re.sub(r"%[-+ #0]*[\d.]*l*[diouxXfFeEgGaAcsp%]", " ", s)
    return sum(1 for t in s.split() if re.search(r"[A-Za-z0-9]", t))

def spans(masked, names, opener="("):
    out = []
    for name in names:
        for m in re.finditer(r"\b" + name + r"\s*\(", masked):
            i = masked.find("(", m.start())
            if opener == "{":
                i = masked.find("{", i)
            depth, j = 0, i
            close = ")" if opener == "(" else "}"
            while j < len(masked):
                depth += (masked[j] == opener) - (masked[j] == close)
                if depth == 0: break
                j += 1
            out.append((m.start(), j+1, name))
    return out

def inside(pos, span_list):
    return [x for x in span_list if x[0] <= pos < x[1]]

items = []  # (group, where, text)
def add(group, where, text):
    if words(text): items.append((group, where, text))

# --- catalog, read as data so keywords/summaries/ids cannot leak in ---
cat = strip_comments((ROOT/"src/ui/settings_catalog.h").read_text())
def block(name):
    i = cat.index(name); i = cat.index("{", cat.index("=", i))
    masked, depth, j = mask_strings(cat), 0, i
    while True:
        depth += (masked[j] == "{") - (masked[j] == "}")
        if depth == 0: return cat[i:j+1]
        j += 1
def entries(name):
    text, masked, out, depth, start = block(name), None, [], 0, None
    masked = mask_strings(text)
    for i, c in enumerate(masked):
        if c == "{":
            depth += 1
            if depth == 2: start = i
        elif c == "}":
            if depth == 2: out.append(text[start:i+1])
            depth -= 1
    return out
def fields(entry):  # string fields in order; enums/bools stay in the raw text
    return [t for _, _, t in literals(entry)]

listed, groups = {}, set()
for e in entries("kPanes"):
    f = fields(e)  # label, slug, summary, icon
    pane = re.search(r"Pane::(\w+)", e).group(1); groups.add(re.search(r"Group::(\w+)", e).group(1))
    if not re.search(r",\s*false\s*}$", e.strip()):
        listed[pane] = f[0]; add("catalog panes", pane, f[0])
for g in sorted(groups):
    m = re.search(r"Group::%s: return \"([^\"]+)\"" % g, cat); add("catalog groups", g, m.group(1))
# Extras are search answers only; their section never becomes a card.
sys_src = strip_comments((ROOT/"src/ecs/settings_system.h").read_text())
m = re.search(r"row_is_extra.*?\{(.*?)\}", sys_src, re.S)
extras = set(re.findall(r'"([^"]+)"', m.group(1)))
sections, used_badges = set(), set()
for e in entries("kRows"):
    pane = re.search(r"Pane::(\w+)", e).group(1)
    if pane not in listed: continue
    f = fields(e)  # id, title, keywords, section
    add("catalog row titles", f[0], f[1])
    if f[0] not in extras and len(f) > 3 and f[3] and (pane, f[3]) not in sections:
        sections.add((pane, f[3])); add("catalog sections", pane, f[3])
for e in entries("kGaps"):
    pane = re.search(r"Pane::(\w+)", e).group(1)
    if pane not in listed: continue
    f = fields(e)  # id, title, detail, keywords
    used_badges.add(re.search(r"Badge::(\w+)", e).group(1))
    add("catalog gaps", f[0], f[1]); add("catalog gap details", f[0], f[2])
for b in sorted(used_badges):
    m = re.search(r"Badge::%s: return \"([^\"]+)\"" % b, cat); add("catalog badges", b, m.group(1))
# origin_mark/origin_help deliberately unread: legend is out of the count.

# --- renderer and memory messages: every literal, minus named exclusions ---
for rel in ("src/ecs/settings_system.h", "src/ecs/memory_page.h"):
    src = strip_comments((ROOT/rel).read_text()); masked = mask_strings(src)
    dead = spans(masked, DEAD, "{") if "settings_system" in rel else []
    for name in DEAD if dead else ():
        calls = [m for m in re.finditer(r"\b"+name+r"\s*\(", masked)]
        assert len(calls) == 1, f"{name} gained a caller; count it again"
    excluded = spans(masked, EXCLUDED_CALLS)
    rotate = spans(masked, ("rotate_choice",))  # (… label, debug key, …)
    seen_rotate = set()
    # The catalog title is what a row draws; the renderer's copy of it
    # in row_name/render_notify_kind_row/transfer_row is never shown.
    title_calls = spans(masked, ("row_name", "row_name_with",
                                 "render_notify_kind_row", "transfer_row"))
    seen_title = set()
    for start, end, text in literals(src):
        line = src.count("\n", 0, start) + 1
        if "#include" in src[src.rfind("\n",0,start)+1:start]: continue
        if inside(start, dead) or inside(start, excluded): continue
        call = inside(start, rotate)
        if call:
            if call[0][0] in seen_rotate: continue
            seen_rotate.add(call[0][0])
        tc = inside(start, title_calls)
        if tc and text != "All shortcuts":
            key = min(x[0] for x in tc)
            if key not in seen_title:
                seen_title.add(key); continue
        before, after = masked[:start].rstrip(), masked[end:].lstrip()
        if before.endswith(("==", "!=")) or after.startswith(("==", "!=")): continue
        if re.fullmatch(r"[a-z][a-z0-9_]*", text) and text not in VISIBLE_LOWER: continue
        if re.fullmatch(r"_[a-z0-9_]+|[a-z]+\.[a-z]+", text): continue
        add(rel, f"{rel}:{line}", text)

if "--list" in sys.argv:
    for g, w, t in items: print(f"{words(t)}\t{g}\t{w}\t{t!r}")
from collections import Counter
c = Counter()
for g, _, t in items: c[g] += words(t)
for g in sorted(c): print(f"{c[g]:6d}  {g}")
print(f"{sum(c.values()):6d}  TOTAL  ({len(items)} sites)")
