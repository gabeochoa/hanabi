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

The rule, as a gate: every key `Settings::write_save_file` persists must
appear in CLASS below, with one of:

  settings   -- a real preference: CONTROL names the catalog row id in
                src/ui/settings_catalog.h that owns it, and the row must
                be dispatched in src/ecs/settings_system.h (a catalog row
                that exists but never renders is not a control). A key
                that holds several choices, like the experiments map,
                names every row in a tuple instead.
  ui_state   -- remembered UI state (window size, split layout, last view):
                toggled from the chrome itself, not a hidden preference.
  per_thread -- per-thread / per-turn state (stars, mutes, per-thread theme):
                set from rows, menus and interaction, not a global pref.
  account    -- mirrored from the account; not locally settable.
  internal   -- bookkeeping, not a user preference at all.

A key added to settings.json without a CLASS entry fails this gate --
that is the whole point: the audit cannot quietly go stale. A CONTROL
that names a row that does not exist, or is never dispatched, fails too.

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

# key -> (class, control-or-reason)
CLASS = {
    # --- settings: real preferences, each with its Settings-page row ---
    "theme": ("settings", "palette"),
    "theme_accent": ("settings", "accent"),
    "theme_highlight": ("settings", "highlight"),
    "font": ("settings", "font"),
    "font_weight": ("settings", "font_weight"),
    "background": ("settings", "background"),
    "background_dim": ("settings", "background_dim"),
    "background_color": ("settings", "background"),
    "background_photo": ("settings", "background"),
    "icon_set": ("settings", "icon_set"),
    "user_font": ("settings", "user_font"),
    "assistant_font": ("settings", "assistant_font"),
    "user_font_weight": ("settings", "user_font_weight"),
    "assistant_font_weight": ("settings", "assistant_font_weight"),
    "code_font": ("settings", "code_font"),
    "code_font_size": ("settings", "code_font_size"),
    "prompt_font": ("settings", "prompt_font"),
    "prompt_font_size": ("settings", "prompt_font_size"),
    "theme_contrast": ("settings", "theme_contrast"),
    "panel_animation_ms": ("settings", "panel_animation"),
    "time_format": ("settings", "time_format"),
    "wrap_code_lines": ("settings", "wrap_code_lines"),
    "user_text_scale": ("settings", "user_text_size"),
    "assistant_text_scale": ("settings", "assistant_text_size"),
    "line_spacing": ("settings", "line_spacing"),
    "pane_focus_ring": ("settings", "pane_focus_ring"),
    "pane_ring_strength": ("settings", "pane_ring_strength"),
    "text_scale": ("settings", "text_size"),
    "transcript_width_choice": ("settings", "transcript_width"),
    "context_detail": ("settings", "context_detail"),
    "disclosure_chips_open": ("settings", "disclosure_chips"),
    "chip_subagents": ("settings", "chip_subagents"),
    "chip_nodes": ("settings", "chip_nodes"),
    "chip_model": ("settings", "chip_model"),
    "chip_context": ("settings", "chip_context"),
    "chip_skills": ("settings", "chip_skills"),
    "chip_changes": ("settings", "chip_changes"),
    "chip_plan": ("settings", "chip_plan"),
    "chip_subagents": ("settings", "chip_subagents"),
    "chip_nodes": ("settings", "chip_nodes"),
    "chip_model": ("settings", "chip_model"),
    "chip_context": ("settings", "chip_context"),
    "chip_skills": ("settings", "chip_skills"),
    "chip_changes": ("settings", "chip_changes"),
    "chip_plan": ("settings", "chip_plan"),
    "thinking_open_by_default": ("settings", "thinking_open_by_default"),
    "deliveries_open_by_default": ("settings", "deliveries_open_by_default"),
    "theme_rotate_secs": ("settings", "theme_rotate"),
    "restore_tabs": ("settings", "restore_tabs"),
    "preview_tabs": ("settings", "preview_tabs"),
    "double_click_tab_handle_zoom": ("settings", "double_click_tab_handle_zoom"),
    "confirm_quit": ("settings", "confirm_quit"),
    "quit_shortcut_mode": ("settings", "confirm_quit"),
    "escape_stops": ("settings", "escape_stops"),
    "inbox_triage": ("settings", "inbox_triage"),
    # Bindings are displayed in the inbox_triage row; the setter is unused
    # (no caller), so there is nothing a reader set that they cannot undo.
    "triage_bindings": ("settings", "inbox_triage"),
    "send_chords": ("settings", "send_chords"),
    "experiments": ("settings", ("send_chords", "node_picker_kinds",
                                   "element_table_tools", "pinch_pane_zoom")),
    "changed_file_rows": ("settings", "changed_file_rows"),
    "diff_cards": ("settings", "diff_cards"),
    "diff_layout": ("settings", "diff_layout"),
    "diff_colors": ("settings", "diff_colors"),
    "diff_hide_whitespace": ("settings", "diff_hide_whitespace"),
    "send_key": ("settings", "send_key"),
    "session_sort_order": ("settings", "sort_order"),
    "session_grouping": ("settings", "group_by"),
    "only_ungrouped": ("settings", "only_ungrouped"),
    "compress_runs": ("settings", "compress_runs"),
    "tool_calls_in_chat": ("settings", "tool_calls_in_chat"),
    "response_streaming": ("settings", "response_streaming"),
    "fold_background_updates": ("settings", "fold_background_updates"),
    "render_math": ("settings", "render_math"),
    "open_at_last_message": ("settings", "open_at_last_message"),
    "jump_to_latest": ("settings", "jump_latest"),
    "load_earlier_automatically": ("settings", "load_earlier_automatically"),
    "pin_prompt_at_top": ("settings", "pin_prompt_at_top"),
    "broadcast_mode": ("settings", "broadcast_mode"),
    "show_minimap": ("settings", "minimap"),
    "minimap_hidden_marks": ("settings", "minimap_marks"),
    "show_reasoning": ("settings", "reasoning"),
    "fold_long_messages": ("settings", "fold_long"),
    "show_date_dividers": ("settings", "date_dividers"),
    "show_finished_subagents": ("settings", "subagents"),
    "yap_level": ("settings", "yap"),
    "find_newest_first": ("settings", "find_newest"),
    "auto_name_threads": ("settings", "auto_name_threads"),
    "notifications_enabled": ("settings", "notify_show"),
    "notify_finished": ("settings", "notify_finished"),
    "notify_blocked": ("settings", "notify_blocked"),
    "notify_waiting": ("settings", "notify_waiting"),
    "notify_updates": ("settings", "notify_updates"),
    "notify_subagents": ("settings", "notify_subagents"),
    "notification_sound": ("settings", "notify_sound"),
    "run_chime": ("settings", "run_chime"),
    "quiet_start_minutes": ("settings", "quiet_hours"),
    "quiet_end_minutes": ("settings", "quiet_hours"),
    "send_usage_data": ("settings", "usage_data"),
    "spotlight_indexing": ("settings", "spotlight_indexing"),
    "export_dir": ("settings", "export"),
    "cache_cap_bytes": ("settings", "disk_cap"),
    "transcript_cache_threads": ("settings", "transcript_cache_threads"),
    "transcript_cache_messages": ("settings", "transcript_cache_messages"),
    "message_index_bytes": ("settings", "message_index_size"),
    "auto_archive_days": ("settings", "auto_archive"),
    "auto_settle_idle": ("settings", "auto_settle_idle"),
    "auto_settle_days": ("settings", "auto_settle_days"),
    "memory_backend": ("settings", "memory_backend"),
    "default_model": ("settings", "default_model"),
    "default_effort": ("settings", "default_effort"),
    "native_diff_companion": ("settings", "native_diffs"),
    "open_items_in": ("settings", "open_items_in"),
    "tasks_in_companion": ("settings", "tasks_in_companion"),
    "companions_json": ("ui_state", "one Companion per conversation: its tabs and posture"),
    "store_urls": ("settings", "store_urls"),
    "plugin_installs_json": ("settings", "store_installed"),
    "plugin_storage_json": ("settings", "store_installed"),
    "composer_templates": ("settings", "templates"),
    "shortcuts": ("settings", "command_chords"),
    "keybindings": ("settings", "command_chords"),
    "shortcuts_off": ("settings", "command_chords"),
    "global_shortcuts": ("settings", "global_chords"),
    "global_shortcuts_off": ("settings", "global_chords"),
    "capture_hotkey": ("settings", "global_chords"),
    "capture_app_text": ("settings", "global_chords"),
    "show_timestamps": ("settings", "timestamps"),
    "mark_status": ("settings", "mark_status"),
    "mark_pin": ("settings", "mark_pin"),
    "mark_muted_bell": ("settings", "mark_muted_bell"),
    "mark_archive": ("settings", "mark_archive"),
    "mark_last_updated": ("settings", "mark_last_updated"),
    "mark_subagent_total": ("settings", "mark_subagent_total"),
    "mark_working_subagents": ("settings", "mark_working_subagents"),
    "thread_colours": ("settings", "thread_colours"),
    "station_layout": ("settings", "station_layout"),
    "backend_endpoint": ("settings", "endpoint"),
    "apply_mode": ("settings", "apply_mode"),
    "bare_replies": ("settings", "bare_replies"),
    "dock_badge": ("settings", "dock_badge"),
    "hide_sessions_matching": ("settings", "hide_matching"),
    "menu_bar_counts": ("settings", "menu_bar_counts"),
    "needs_you_first": ("settings", "needs_you_first"),
    "run_music": ("settings", "run_music"),
    "search_content": ("settings", "search_content"),
    "search_include_archived": ("settings", "search_archived"),
    "search_include_settings": ("settings", "search_settings"),
    "search_include_subagents": ("settings", "search_subagents"),
    "search_panel_live": ("settings", "search_live"),
    "show_hidden_sessions": ("settings", "show_hidden"),
    "spoken_alerts": ("settings", "spoken_alerts"),
    "spoken_blocked": ("settings", "spoken_blocked"),
    "spoken_finished": ("settings", "spoken_finished"),
    "spoken_waiting": ("settings", "spoken_waiting"),
    "triage_enabled": ("settings", "inbox_triage"),
    "collapsed_sections": ("ui_state", "sidebar section folds"),
    "sidebar_panel": ("ui_state", "lit sidebar panel"),
    "finish_watches": ("per_thread", "one-shot finish watches"),
    "notifications_before_quiet": ("internal", "Quiet undo snapshot"),
    "slash_usage": ("internal", "slash menu ranking"),
    "workspaces_json": ("ui_state", "workspace bar chips"),
    # --- ui_state: remembered UI state, toggled from the chrome itself ---
    "window_width": ("ui_state", "window frame"),
    "window_height": ("ui_state", "window frame"),
    "sidebar_collapsed": ("ui_state", "sidebar collapse button"),
    "web_panel": ("ui_state", "the drawer's panel, migrated into a tab once at launch and cleared"),
    "settings_pane": ("ui_state", "sheet reopens on its last pane"),
    "seen_welcome": ("ui_state", "Help > Welcome Tour reopens it"),
    "selected_view": ("ui_state", "last-selected view"),
    "split_open": ("ui_state", "split controls"),
    "split_ratio": ("ui_state", "split drag"),
    "split_focused_pane": ("ui_state", "split focus"),
    "split_panes": ("ui_state", "split controls"),
    "subagent_sidebar_open": ("ui_state", "sub-agent sidebar toggle"),
    "open_tabs": ("ui_state", "restored tabs"),
    "active_tab": ("ui_state", "restored tabs"),
    "pinned_tabs": ("ui_state", "restored tabs"),
    "tab_layout": ("ui_state", "restored tab layout"),
    "pane_zoom_path": ("ui_state", "where the reader was standing in the layout"),
    "last_session": ("ui_state", "restored session"),
    "collapsed_shelves": ("ui_state", "sidebar shelves"),
    "acknowledged_blocked": ("ui_state", "dismissed blocked badges"),
    "expanded_parents": ("ui_state", "sidebar expansion"),
    "row_order": ("ui_state", "sidebar drag order"),
    "artifacts_scope": ("ui_state", "the Artifacts pane's scope switch"),
    "artifacts_sort": ("ui_state", "the Artifacts pane's sort menu"),
    "artifacts_kinds": ("ui_state", "the Artifacts pane's kind filter"),
    "launch_setups": ("ui_state", "saved launch setups, saved and removed in the options popover"),
    # --- per_thread: per-thread / per-turn state, set from rows + menus ---
    "starred": ("per_thread", "star toggles on rows"),
    "archived": ("per_thread", "archive actions on rows"),
    "muted": ("per_thread", "mute actions on rows"),
    "thread_settlement": ("per_thread", "settle and auto-settle opt-out on rows"),
    "session_theme": ("per_thread", "per-thread theme menu"),
    "sound_override": ("per_thread", "per-thread sound menu"),
    "tool_fold": ("per_thread", "tool-section folding"),
    "starred_turns": ("per_thread", "starred turns in transcripts"),
    "last_read": ("per_thread", "read position per thread"),
    "read_seq": ("per_thread", "read sequence per thread"),
    # --- account: mirrored from the account, not locally settable ---
    "account_autocompact": ("account", "server prefs + /autocompact"),
    # --- internal: bookkeeping, not a user preference ---
    "pins_migrated_to_web": ("internal", "one-time migration marker"),
    "visual_migration": ("internal", "one-time migration marker"),
    "appearance_file_applied": ("internal", "the last appearance value seen in .settings.json or an imported layout, so an unchanged file can't undo a change made in the app"),
}


def persisted_keys():
    src = open(os.path.join(ROOT, "src/settings.cpp"), encoding="utf-8").read()
    m = re.search(r"void Settings::write_save_file.*?bool Settings::export_to",
                  src, re.S)
    assert m, "write_save_file not found"
    # The big per-thread maps serialize straight to bytes (json_map)
    # rather than through a JSON tree; they're persisted all the same.
    return sorted(set(re.findall(r'j\["([a-z_0-9]+)"\]', m.group(0)))
                  | set(re.findall(r'json_map\(bytes, "([a-z_0-9]+)"',
                                   m.group(0))))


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
                          f"(add it to CLASS in check_settings_parity.py)")
    for key in sorted(CLASS):
        if key not in persisted:
            errors.append(f"stale CLASS entry, no longer persisted: {key}")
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
