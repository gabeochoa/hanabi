#pragma once

// What every key in settings.json is, which row owns it, and whether that
// row may reset it.
//
// This table used to live only in scripts/check_settings_parity.py, where it
// could stop a hidden preference shipping but couldn't help the app do
// anything. The chassis needs the same facts at run time: a row's reset has
// to know exactly which keys are its own (a neighbour is never collateral),
// the loader has to know which keys this build understands so a future
// build's keys survive a save here, and Settings has to say which config
// lives in files on purpose. One table, read by the app and by the checker,
// so the two can't drift.
//
// `resettable` is a deliberate claim, not a default. Templates, plugins,
// saved views and chords all have their own way back, and clearing any of
// them from a quiet button under a switch would cost more than it saves.
// A row key that isn't resettable says why in `detail`; the checker refuses
// one that doesn't.

#include <array>
#include <string_view>
#include <vector>

namespace hanabi::settings_keys {

enum class Kind { Row, UiState, PerThread, Account, Internal };

struct Key {
    // A top-level key, or one dotted path where a map holds several rows
    // (the experiments map). Reset works at this granularity, which is what
    // keeps one Labs switch from clearing its neighbours in the same map.
    const char* path;
    Kind kind;
    const char* row;     // the catalog row that owns it, for Kind::Row
    const char* detail;  // why it isn't a resettable row preference
    bool resettable;
};

inline constexpr auto kKeys = std::to_array<Key>({
    {"theme", Kind::Row, "palette", "", true},
    {"theme_accent", Kind::Row, "accent", "", true},
    {"theme_highlight", Kind::Row, "highlight", "", true},
    {"font", Kind::Row, "font", "", true},
    {"font_weight", Kind::Row, "font_weight", "", true},
    {"background", Kind::Row, "background", "", true},
    {"background_dim", Kind::Row, "background_dim", "", true},
    {"background_color", Kind::Row, "background", "", true},
    {"background_photo", Kind::Row, "background", "", true},
    {"icon_set", Kind::Row, "icon_set", "", true},
    {"user_font", Kind::Row, "user_font", "", true},
    {"assistant_font", Kind::Row, "assistant_font", "", true},
    {"user_font_weight", Kind::Row, "user_font_weight", "", true},
    {"assistant_font_weight", Kind::Row, "assistant_font_weight", "", true},
    {"code_font", Kind::Row, "code_font", "", true},
    {"code_font_size", Kind::Row, "code_font_size", "", true},
    {"user_text_scale", Kind::Row, "user_text_size", "", true},
    {"assistant_text_scale", Kind::Row, "assistant_text_size", "", true},
    {"line_spacing", Kind::Row, "line_spacing", "", true},
    {"pane_focus_ring", Kind::Row, "pane_focus_ring", "", true},
    {"pane_ring_strength", Kind::Row, "pane_ring_strength", "", true},
    {"text_scale", Kind::Row, "text_size", "", true},
    {"transcript_width_choice", Kind::Row, "transcript_width", "", true},
    {"context_detail", Kind::Row, "context_detail", "", true},
    {"disclosure_chips_open", Kind::Row, "disclosure_chips", "", true},
    {"chip_subagents", Kind::Row, "chip_subagents", "", true},
    {"chip_nodes", Kind::Row, "chip_nodes", "", true},
    {"chip_model", Kind::Row, "chip_model", "", true},
    {"chip_context", Kind::Row, "chip_context", "", true},
    {"chip_skills", Kind::Row, "chip_skills", "", true},
    {"chip_changes", Kind::Row, "chip_changes", "", true},
    {"chip_plan", Kind::Row, "chip_plan", "", true},
    {"thinking_open_by_default", Kind::Row, "thinking_open_by_default", "", true},
    {"deliveries_open_by_default", Kind::Row, "deliveries_open_by_default", "", true},
    {"theme_rotate_secs", Kind::Row, "theme_rotate", "", true},
    {"restore_tabs", Kind::Row, "restore_tabs", "", true},
    {"preview_tabs", Kind::Row, "preview_tabs", "", true},
    {"double_click_tab_handle_zoom", Kind::Row, "double_click_tab_handle_zoom", "", true},
    {"confirm_quit", Kind::Row, "confirm_quit", "", true},
    {"quit_shortcut_mode", Kind::Row, "confirm_quit", "", true},
    {"escape_stops", Kind::Row, "escape_stops", "", true},
    {"inbox_triage", Kind::Row, "inbox_triage", "", true},
    {"triage_bindings", Kind::Row, "inbox_triage", "", true},
    {"send_chords", Kind::Row, "send_chords", "", true},
    {"experiments.sendChords", Kind::Row, "send_chords", "", true},
    {"experiments.nodePickerKinds", Kind::Row, "node_picker_kinds", "", true},
    {"experiments.pinchPaneZoom", Kind::Row, "pinch_pane_zoom", "", true},
    {"experiments.elementTableTools", Kind::Row, "element_table_tools", "", true},
    {"changed_file_rows", Kind::Row, "changed_file_rows", "", true},
    {"diff_cards", Kind::Row, "diff_cards", "", true},
    {"diff_layout", Kind::Row, "diff_layout", "", true},
    {"diff_colors", Kind::Row, "diff_colors", "", true},
    {"diff_hide_whitespace", Kind::Row, "diff_hide_whitespace", "", true},
    {"send_key", Kind::Row, "send_key", "", true},
    {"session_sort_order", Kind::Row, "sort_order", "", true},
    {"session_grouping", Kind::Row, "group_by", "", true},
    {"only_ungrouped", Kind::Row, "only_ungrouped", "", true},
    {"compress_runs", Kind::Row, "compress_runs", "", true},
    {"tool_calls_in_chat", Kind::Row, "tool_calls_in_chat", "", true},
    {"response_streaming", Kind::Row, "response_streaming", "", true},
    {"fold_background_updates", Kind::Row, "fold_background_updates", "", true},
    {"render_math", Kind::Row, "render_math", "", true},
    {"open_at_last_message", Kind::Row, "open_at_last_message", "", true},
    {"jump_to_latest", Kind::Row, "jump_latest", "", true},
    {"load_earlier_automatically", Kind::Row, "load_earlier_automatically", "", true},
    {"pin_prompt_at_top", Kind::Row, "pin_prompt_at_top", "", true},
    {"broadcast_mode", Kind::Row, "broadcast_mode", "", true},
    {"show_minimap", Kind::Row, "minimap", "", true},
    {"minimap_hidden_marks", Kind::Row, "minimap_marks", "", true},
    {"show_reasoning", Kind::Row, "reasoning", "", true},
    {"fold_long_messages", Kind::Row, "fold_long", "", true},
    {"show_date_dividers", Kind::Row, "date_dividers", "", true},
    {"show_finished_subagents", Kind::Row, "subagents", "", true},
    {"yap_level", Kind::Row, "yap", "", true},
    {"find_newest_first", Kind::Row, "find_newest", "", true},
    {"auto_name_threads", Kind::Row, "auto_name_threads", "", true},
    {"notifications_enabled", Kind::Row, "notify_show", "", true},
    {"notify_finished", Kind::Row, "notify_finished", "", true},
    {"notify_blocked", Kind::Row, "notify_blocked", "", true},
    {"notify_waiting", Kind::Row, "notify_waiting", "", true},
    {"notify_updates", Kind::Row, "notify_updates", "", true},
    {"notify_subagents", Kind::Row, "notify_subagents", "", true},
    {"notification_sound", Kind::Row, "notify_sound", "", true},
    {"run_chime", Kind::Row, "run_chime", "", true},
    {"quiet_start_minutes", Kind::Row, "quiet_hours", "", true},
    {"quiet_end_minutes", Kind::Row, "quiet_hours", "", true},
    {"send_usage_data", Kind::Row, "usage_data", "", true},
    {"spotlight_indexing", Kind::Row, "spotlight_indexing", "", true},
    {"export_dir", Kind::Row, "export", "", true},
    {"cache_cap_bytes", Kind::Row, "disk_cap", "", true},
    {"transcript_cache_threads", Kind::Row, "transcript_cache_threads", "", true},
    {"transcript_cache_messages", Kind::Row, "transcript_cache_messages", "", true},
    {"message_index_bytes", Kind::Row, "message_index_size", "", true},
    {"auto_archive_days", Kind::Row, "auto_archive", "", true},
    {"auto_settle_idle", Kind::Row, "auto_settle_idle", "", true},
    {"auto_settle_days", Kind::Row, "auto_settle_days", "", true},
    {"memory_backend", Kind::Row, "memory_backend", "", true},
    {"default_model", Kind::Row, "default_model", "", true},
    {"default_effort", Kind::Row, "default_effort", "", true},
    {"native_diff_companion", Kind::Row, "native_diffs", "", true},
    {"open_items_in", Kind::Row, "open_items_in", "", true},
    {"tasks_in_companion", Kind::Row, "tasks_in_companion", "", true},
    {"companions_json", Kind::UiState, "", "one Companion per conversation: its tabs and posture", false},
    {"store_urls", Kind::Row, "store_urls", "configured stores, removed one at a time in the Store pane", false},
    {"plugin_installs_json", Kind::Row, "store_installed", "installed plugins and their consent", false},
    {"plugin_storage_json", Kind::Row, "store_installed", "plugin data, not a preference", false},
    {"composer_templates", Kind::Row, "templates", "the reader's templates, not a preference to clear from one switch", false},
    {"shortcuts", Kind::Row, "command_chords", "Keyboard owns one confirmed reset for every chord", false},
    {"keybindings", Kind::Row, "command_chords", "file-only rules, kept verbatim so a bad rule stays the reader's to fix", false},
    {"shortcuts_off", Kind::Row, "command_chords", "Keyboard owns one confirmed reset for every chord", false},
    {"global_shortcuts", Kind::Row, "global_chords", "Keyboard owns one confirmed reset for every chord", false},
    {"global_shortcuts_off", Kind::Row, "global_chords", "Keyboard owns one confirmed reset for every chord", false},
    {"capture_hotkey", Kind::Row, "global_chords", "a macOS-wide chord and its permission, switched in Keyboard", false},
    {"capture_app_text", Kind::Row, "global_chords", "beside the capture chord it belongs to", false},
    {"show_timestamps", Kind::Row, "timestamps", "", true},
    {"mark_status", Kind::Row, "mark_status", "", true},
    {"mark_pin", Kind::Row, "mark_pin", "", true},
    {"mark_muted_bell", Kind::Row, "mark_muted_bell", "", true},
    {"mark_archive", Kind::Row, "mark_archive", "", true},
    {"mark_last_updated", Kind::Row, "mark_last_updated", "", true},
    {"mark_subagent_total", Kind::Row, "mark_subagent_total", "", true},
    {"mark_working_subagents", Kind::Row, "mark_working_subagents", "", true},
    {"thread_colours", Kind::Row, "thread_colours", "", true},
    {"station_layout", Kind::Row, "station_layout", "", true},
    {"backend_endpoint", Kind::Row, "endpoint", "the live client switches backends itself; a stored-id reset wouldn't switch it", false},
    {"apply_mode", Kind::Row, "apply_mode", "", true},
    {"bare_replies", Kind::Row, "bare_replies", "", true},
    {"dock_badge", Kind::Row, "dock_badge", "", true},
    {"hide_sessions_matching", Kind::Row, "hide_matching", "", true},
    {"menu_bar_counts", Kind::Row, "menu_bar_counts", "", true},
    {"needs_you_first", Kind::Row, "needs_you_first", "", true},
    {"run_music", Kind::Row, "run_music", "", true},
    {"search_content", Kind::Row, "search_content", "", true},
    {"search_include_archived", Kind::Row, "search_archived", "", true},
    {"search_include_settings", Kind::Row, "search_settings", "", true},
    {"search_include_subagents", Kind::Row, "search_subagents", "", true},
    {"search_panel_live", Kind::Row, "search_live", "", true},
    {"show_hidden_sessions", Kind::Row, "show_hidden", "", true},
    {"spoken_alerts", Kind::Row, "spoken_alerts", "", true},
    {"spoken_blocked", Kind::Row, "spoken_blocked", "", true},
    {"spoken_finished", Kind::Row, "spoken_finished", "", true},
    {"spoken_waiting", Kind::Row, "spoken_waiting", "", true},
    {"triage_enabled", Kind::Row, "inbox_triage", "", true},
    {"collapsed_sections", Kind::UiState, "", "sidebar section folds", false},
    {"sidebar_panel", Kind::UiState, "", "lit sidebar panel", false},
    {"finish_watches", Kind::PerThread, "", "one-shot finish watches", false},
    {"notifications_before_quiet", Kind::Internal, "", "Quiet undo snapshot", false},
    {"slash_usage", Kind::Internal, "", "slash menu ranking", false},
    {"workspaces_json", Kind::UiState, "", "workspace bar chips", false},
    {"window_width", Kind::UiState, "", "window frame", false},
    {"window_height", Kind::UiState, "", "window frame", false},
    {"sidebar_collapsed", Kind::UiState, "", "sidebar collapse button", false},
    {"web_panel", Kind::UiState, "", "the drawer's panel, migrated into a tab once at launch and cleared", false},
    {"settings_pane", Kind::UiState, "", "sheet reopens on its last pane", false},
    {"seen_welcome", Kind::UiState, "", "Help > Welcome Tour reopens it", false},
    {"selected_view", Kind::UiState, "", "last-selected view", false},
    {"split_open", Kind::UiState, "", "split controls", false},
    {"split_ratio", Kind::UiState, "", "split drag", false},
    {"split_focused_pane", Kind::UiState, "", "split focus", false},
    {"split_panes", Kind::UiState, "", "split controls", false},
    {"subagent_sidebar_open", Kind::UiState, "", "sub-agent sidebar toggle", false},
    {"open_tabs", Kind::UiState, "", "restored tabs", false},
    {"active_tab", Kind::UiState, "", "restored tabs", false},
    {"pinned_tabs", Kind::UiState, "", "restored tabs", false},
    {"tab_layout", Kind::UiState, "", "restored tab layout", false},
    {"pane_zoom_path", Kind::UiState, "", "where the reader was standing in the layout", false},
    {"last_session", Kind::UiState, "", "restored session", false},
    {"collapsed_shelves", Kind::UiState, "", "sidebar shelves", false},
    {"acknowledged_blocked", Kind::UiState, "", "dismissed blocked badges", false},
    {"expanded_parents", Kind::UiState, "", "sidebar expansion", false},
    {"row_order", Kind::UiState, "", "sidebar drag order", false},
    {"artifacts_scope", Kind::UiState, "", "the Artifacts pane's scope switch", false},
    {"artifacts_sort", Kind::UiState, "", "the Artifacts pane's sort menu", false},
    {"artifacts_kinds", Kind::UiState, "", "the Artifacts pane's kind filter", false},
    {"launch_setups", Kind::UiState, "", "saved launch setups, saved and removed in the options popover", false},
    {"starred", Kind::PerThread, "", "star toggles on rows", false},
    {"archived", Kind::PerThread, "", "archive actions on rows", false},
    {"muted", Kind::PerThread, "", "mute actions on rows", false},
    {"thread_settlement", Kind::PerThread, "", "settle and auto-settle opt-out on rows", false},
    {"session_theme", Kind::PerThread, "", "per-thread theme menu", false},
    {"sound_override", Kind::PerThread, "", "per-thread sound menu", false},
    {"tool_fold", Kind::PerThread, "", "tool-section folding", false},
    {"starred_turns", Kind::PerThread, "", "starred turns in transcripts", false},
    {"last_read", Kind::PerThread, "", "read position per thread", false},
    {"read_seq", Kind::PerThread, "", "read sequence per thread", false},
    {"account_autocompact", Kind::Account, "", "server prefs + /autocompact", false},
    {"pins_migrated_to_web", Kind::Internal, "", "one-time migration marker", false},
    {"visual_migration", Kind::Internal, "", "one-time migration marker", false},
    {"appearance_file_applied", Kind::Internal, "", "the last appearance value seen in .settings.json or an imported layout, so an unchanged file can't undo a change made in the app", false},
    {"saved_views", Kind::Row, "restore_views", "the reader's saved views; Custom Views restores the originals on purpose", false},
    {"removed_builtin_views", Kind::Row, "restore_views", "deleted built-ins, restored from Custom Views", false},
    {"saved_views_unreadable", Kind::Internal, "", "raw saved views a future build may recover", false},
});

// Keys this build reads but no longer writes. The loader knows them, so it
// doesn't preserve them as another build's work.
inline constexpr auto kLegacyKeys = std::to_array<const char*>({
    "transcript_width",
});

// The per-thread choices a row's current value can replace. Hanabi has no
// settings scopes -- a value belongs to this Mac, the account or the server,
// and nothing inherits -- so these three thread-level overrides are the
// only "apply to all" a client can honestly offer on its own. Each names
// the state it clears; Settings owns how.
struct Overrides {
    const char* row;
    const char* state;  // "session_theme", "sound_override" or "auto_opt_out"
    const char* noun;   // what one override is called in the row
};

inline constexpr auto kOverrides = std::to_array<Overrides>({
    {"palette", "session_theme", "thread theme"},
    {"notify_sound", "sound_override", "thread sound"},
    {"auto_settle_idle", "auto_opt_out", "thread opt-out"},
});

inline const Overrides* overrides_for(std::string_view row) {
    for (const Overrides& o : kOverrides)
        if (row == o.row) return &o;
    return nullptr;
}

// Config that lives in a file because a form would be the wrong place for
// it: addresses, credentials, paths and rules. Settings lists these as
// rows with no control, which is the difference between deliberate and
// undrawn by accident -- search finds them, and the row names the file and
// the keys rather than leaving a reader to wonder whether the app can do
// the thing at all.
struct FileOnly {
    const char* row;   // the catalog row that admits to it
    const char* file;  // "settings.json" or ".settings.json"
    const char* keys;  // the keys, comma-separated as the row shows them
};

inline constexpr auto kFileOnly = std::to_array<FileOnly>({
    {"file_backends", ".settings.json", "endpoints, default_endpoint"},
    {"file_web_panels", ".settings.json", "web_panels"},
    {"file_chat_providers", ".settings.json", "chat_providers"},
    {"file_stores", ".settings.json", "stores"},
    {"file_layout", ".settings.json",
     "layout_file, theme, background_kind, shader_preset, text_scale, icon_theme, per_thread_themes"},
    {"file_keybindings", "settings.json", "keybindings"},
});

inline const FileOnly* file_only_for(std::string_view row) {
    for (const FileOnly& f : kFileOnly)
        if (row == f.row) return &f;
    return nullptr;
}

inline std::string_view top_level(std::string_view path) {
    const std::size_t dot = path.find('.');
    return dot == std::string_view::npos ? path : path.substr(0, dot);
}

inline bool known_top_level(std::string_view key) {
    for (const Key& k : kKeys)
        if (top_level(k.path) == key) return true;
    for (const char* k : kLegacyKeys)
        if (key == k) return true;
    return false;
}

inline std::vector<const Key*> resettable_for(std::string_view row) {
    std::vector<const Key*> out;
    for (const Key& k : kKeys)
        if (k.resettable && row == k.row) out.push_back(&k);
    return out;
}

}  // namespace hanabi::settings_keys
