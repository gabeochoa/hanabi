#!/usr/bin/env python3
"""iss-xxxx: every Hanabi setting must appear in the Settings page -- or be
classified, explicitly, as something else.

The standing rule (the owner, 2026-09-04): a preference the reader cannot see,
cannot find, and can only undo with a terminal command is not a setting --
it is a trap. The proof case was `restoreManyAnswer`, a
"don't ask again" answer with no way back. Hanabi's proof case already has
its way back: the quit modal's "Don't ask again" writes
`confirm_quit=false`, and Settings > General > "Ask before quitting with
Cmd+Q" re-enables it (menubar.mm).

The rule, as a gate: every key the serialiser persists must appear in
src/ui/settings_keys.h, with one of its kinds -- a catalog row that owns
it, remembered UI state, per-thread state, an account mirror, or internal
bookkeeping. The table lives in the app now because the settings chassis
reads it too: a row's reset needs exactly its own keys, and the loader
needs to know which keys this build understands. This checker reads the
same table rather than keeping a second copy that could drift, and it also
holds the chassis claims: a row key that can't be reset says why, every
file-only row is drawn, and every top-level key the .settings.json parser
accepts is named by one of those rows.

A key added to settings.json without a registry entry fails this gate --
that is the whole point: the audit cannot quietly go stale. A row that
does not exist, or is never dispatched, fails too.

The registry half runs the other way (ST-01): every catalogued row must be
drawn somewhere, and every row must name the card it sits in. The reference
has no such check, which is why eighteen of its rows went missing quietly
while its search kept sending readers to panes that no longer held them.

Usage: python3 scripts/check_settings_parity.py [--selftest]
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The registry, read from the app's own header. Entries are one a line by
# construction; a dotted path (experiments.sendChords) classifies its
# top-level key and can name a different row from its neighbours in the map.
def registry():
    src = open(os.path.join(ROOT, "src/ui/settings_keys.h"),
               encoding="utf-8").read()
    keys = re.findall(
        r'\{"([a-zA-Z_0-9.]+)", Kind::(\w+), "([a-z_0-9]*)", "([^"]*)", (true|false)\}',
        src.split("kKeys")[1].split("kLegacyKeys")[0])
    file_only = re.findall(
        r'\{"([a-z_0-9]+)", "([^"]+)",\s*"([^"]+)"\}',
        src.split("kFileOnly")[1].split("file_only_for")[0])
    overrides = re.findall(r'\{"([a-z_0-9]+)", "([a-z_0-9]+)", "([^"]+)"\}',
                           src.split("kOverrides")[1].split("overrides_for")[0])
    return keys, file_only, overrides


_KIND = {"Row": "settings", "UiState": "ui_state", "PerThread": "per_thread",
         "Account": "account", "Internal": "internal"}


def _class():
    out = {}
    for path, kind, row, detail, _reset in registry()[0]:
        top = path.split(".")[0]
        cls = _KIND[kind]
        if top in out and cls == "settings":
            seen = out[top][1]
            rows = seen if isinstance(seen, tuple) else (seen,)
            out[top] = (cls, rows + (row,) if row not in rows else rows)
        else:
            out[top] = (cls, row if cls == "settings" else detail)
    return out


CLASS = _class()

def persisted_keys():
    src = open(os.path.join(ROOT, "src/settings.cpp"), encoding="utf-8").read()
    m = re.search(r"json Settings::serialize_settings.*?bool Settings::export_to",
                  src, re.S)
    assert m, "serialize_settings not found"
    # The big per-thread maps serialize straight to bytes (json_map)
    # rather than through a JSON tree; they're persisted all the same.
    # Saved views ride through their own codec, which spelled its keys as
    # constants the old regex couldn't see -- three persisted keys sat
    # outside this gate entirely.
    codec = open(os.path.join(ROOT, "src/ui/saved_views_codec.h"),
                 encoding="utf-8").read()
    return sorted(set(re.findall(r'j\["([a-z_0-9]+)"\]', m.group(0)))
                  | set(re.findall(r'json_map\(bytes, "([a-z_0-9]+)"',
                                   m.group(0)))
                  | set(re.findall(r'k\w+Key = "([a-z_0-9]+)"', codec)))


def catalog_rows():
    cat = open(os.path.join(ROOT, "src/ui/settings_catalog.h"),
               encoding="utf-8").read()
    rows = cat.split("kRows")[1].split("kGaps")[0]
    return set(re.findall(r'\{"([a-z_0-9]+)", Pane::', rows))


# Rows a pane draws as a block rather than through render_row. Named here
# rather than inferred, so adding one is a claim somebody makes on purpose.
EXTRAS = {"global_chords", "command_chords", "inbox_triage",
          "store_catalog", "store_installed", "store_urls"}


def dispatched_rows():
    # The sheet's header plus the units defining its large methods: the row
    # dispatch moved with render_row, and reading the header alone would
    # report every row as undrawn.
    sheet = "".join(
        open(os.path.join(ROOT, name), encoding="utf-8").read()
        for name in ("src/ecs/settings_system.h", "src/ecs/settings_unit.cpp",
                     "src/ecs/settings_rows_unit.cpp"))
    return set(re.findall(r'id == "([a-z_0-9]+)"', sheet)) | EXTRAS


def catalog_sections():
    cat = open(os.path.join(ROOT, "src/ui/settings_catalog.h"),
               encoding="utf-8").read()
    rows = cat.split("kRows")[1].split("kGaps")[0]
    return dict(re.findall(
        r'\{"([a-z_0-9]+)", Pane::.*?Origin::\w+, "([^"]*)"', rows, re.S))


def check(persisted=None, rows=None, dispatched=None):
    persisted = persisted if persisted is not None else persisted_keys()
    rows = rows if rows is not None else catalog_rows()
    dispatched = dispatched if dispatched is not None else dispatched_rows()
    errors = []
    for key in persisted:
        if key not in CLASS:
            errors.append(f"unclassified persisted key: {key} "
                          f"(add it to src/ui/settings_keys.h)")
    for key in sorted(CLASS):
        if key not in persisted:
            errors.append(f"stale registry entry, no longer persisted: {key}")
    sections = catalog_sections() if rows == catalog_rows() else {}
    for row, section in sorted(sections.items()):
        if not section:
            errors.append(f"catalogued row '{row}' names no card to sit in")
    for row in sorted(rows):
        if row not in dispatched:
            errors.append(f"catalogued row '{row}' is never drawn "
                          f"(dispatch it in settings_system.h, or make it a gap)")
    for key, (cls, control) in sorted(CLASS.items()):
        if cls != "settings":
            continue
        for row in (control,) if isinstance(control, str) else control:
            if row not in rows:
                errors.append(f"{key}: control row '{row}' not in "
                              f"settings_catalog.h kRows")
            elif row not in dispatched:
                errors.append(f"{key}: control row '{row}' in the catalog "
                              f"but never dispatched in settings_system.h")
    if rows == catalog_rows():
        keys, file_only, overrides = registry()
        for path, kind, row, detail, reset in keys:
            if kind == "Row" and reset == "false" and not detail:
                errors.append(f"{path}: a row key that can't be reset "
                              f"must say why in settings_keys.h")
            if reset == "true" and kind != "Row":
                errors.append(f"{path}: only a row preference can be reset")
        for row, _file, _keys in file_only:
            if row not in rows or row not in dispatched:
                errors.append(f"file-only row '{row}' isn't in the catalog "
                              f"and drawn")
        for row, _state, _noun in overrides:
            if row not in rows:
                errors.append(f"override row '{row}' isn't in the catalog")
        # Every key the local file's parser accepts is named by a row, so
        # a new file-only key can't ship undiscoverable.
        parser = open(os.path.join(ROOT, "src/api/backend_endpoints.cpp"),
                      encoding="utf-8").read()
        top = parser.split("std::string unknownKey;")[1].split("unknownKey = key;")[0]
        accepted = set(re.findall(r'key != "([a-z_0-9]+)"', top))
        named = {k.strip() for _r, f, ks in file_only if f == ".settings.json"
                 for k in ks.split(",")}
        for key in sorted(accepted - named):
            errors.append(f".settings.json key '{key}' is named by no "
                          f"file-only row")
    return errors


def main():
    if "--selftest" in sys.argv:
        # The checker must fail on an unclassified key and on a control row
        # that is not dispatched -- otherwise a future gap would read green.
        errs = check(persisted=["theme", "brand_new_hidden_key"],
                     rows={"palette"}, dispatched={"palette"})
        if not any("brand_new_hidden_key" in e for e in errs):
            print("selftest FAIL: unclassified key passed", file=sys.stderr)
            return 1
        errs = check(persisted=["theme"], rows={"palette"},
                     dispatched=set())
        if not any("never dispatched" in e for e in errs):
            print("selftest FAIL: undispatched row passed", file=sys.stderr)
            return 1
        errs = check(persisted=["experiments"], rows={"send_chords"},
                     dispatched={"send_chords"})
        if not any("node_picker_kinds" in e for e in errs) or \
                not any("element_table_tools" in e for e in errs):
            print("selftest FAIL: a missing experiments row passed",
                  file=sys.stderr)
            return 1
        errs = check()
        if errs:
            print("selftest FAIL: real tree has errors", file=sys.stderr)
            for e in errs:
                print(f"  {e}", file=sys.stderr)
            return 1
        print("check_settings_parity --selftest: PASS")
        return 0
    errs = check()
    if errs:
        print("check_settings_parity: FAIL", file=sys.stderr)
        for e in errs:
            print(f"  {e}", file=sys.stderr)
        return 1
    n_settings = sum(1 for c, _ in CLASS.values() if c == "settings")
    print(f"check_settings_parity: {len(CLASS)} persisted keys, "
          f"{n_settings} with a Settings-page row, "
          f"every key classified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
