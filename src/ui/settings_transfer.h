#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"

namespace hanabi::settings_transfer {

inline constexpr const char* kFileName = "hanabi-settings.json";
inline constexpr int kFormat = 1;
inline constexpr const char* kApp = "hanabi";

// One key to a line, and no hand-counted size. A new setting adds
// its key beside the keys it belongs with; the array learns its
// length from the initializer.
inline constexpr auto kAllowed = std::to_array<std::string_view>({
    "theme",
    "font",
    "font_weight",
    "theme_accent",
    "theme_highlight",
    "theme_rotate_secs",
    "icon_set",
    "text_scale",
    "user_text_scale",
    "assistant_text_scale",
    "user_font",
    "assistant_font",
    "user_font_weight",
    "assistant_font_weight",
    "code_font",
    "code_font_size",
    "line_spacing",
    "pane_focus_ring",
    "pane_ring_strength",
    "transcript_width_choice",
    "show_timestamps",
    "mark_status",
    "mark_pin",
    "mark_muted_bell",
    "mark_archive",
    "mark_last_updated",
    "mark_subagent_total",
    "mark_working_subagents",
    "show_date_dividers",
    "show_reasoning",
    "tool_calls_in_chat",
    "response_streaming",
    "fold_background_updates",
    "render_math",
    "open_at_last_message",
    "show_minimap",
    "minimap_hidden_marks",
    "show_finished_subagents",
    "fold_long_messages",
    "jump_to_latest",
    "load_earlier_automatically",
    "pin_prompt_at_top",
    "broadcast_mode",
    "find_newest_first",
    "context_detail",
    "disclosure_chips_open",
    "diff_cards",
    "diff_layout",
    "diff_colors",
    "diff_hide_whitespace",
    "changed_file_rows",
    "send_chords",
    "send_key",
    "native_diff_companion",
    "tasks_in_companion",
    "yap_level",
    "restore_tabs",
    "preview_tabs",
    "confirm_quit",
    "escape_stops",
    "inbox_triage",
    "triage_bindings",
    "session_grouping",
    "session_sort_order",
    // The hand-arranged sections. No account field carries an ordinary
    // section's order, so this file is the one honest way it reaches
    // another Mac; the export row says so before anybody writes it.
    "row_order",
    "only_ungrouped",
    "notifications_enabled",
    "notify_finished",
    "notify_blocked",
    "notify_waiting",
    "notify_subagents",
    "notify_updates",
    "run_chime",
    "quiet_start_minutes",
    "quiet_end_minutes",
    "global_shortcuts",
    "global_shortcuts_off",
    "shortcuts",
    "shortcuts_off",
    "capture_hotkey",
    "capture_app_text",
    "composer_templates",
    "default_model",
    "default_effort",
    "cache_cap_bytes",
    "thread_colours",
    "session_theme",
    "background",
    "background_dim",
    "compress_runs",
    "sound_override",
    "send_usage_data",
    "experiments",
    "apply_mode",
    "bare_replies",
    "dock_badge",
    "hide_sessions_matching",
    "menu_bar_counts",
    "needs_you_first",
    "run_music",
    "search_content",
    "search_include_archived",
    "search_include_settings",
    "search_include_subagents",
    "search_panel_live",
    "show_hidden_sessions",
    "spoken_alerts",
    "spoken_blocked",
    "spoken_finished",
    "spoken_waiting",
    "triage_enabled",
    "station_layout",
    "background_color",
    "background_photo",
    "auto_archive_days",
    "auto_settle_idle",
    "auto_settle_days",
    "memory_backend",
    "open_items_in",
    "notification_sound",
    "spotlight_indexing",
    "chip_subagents",
    "chip_nodes",
    "chip_model",
    "chip_context",
    "chip_skills",
    "chip_changes",
    "chip_plan",
    "thinking_open_by_default",
    "deliveries_open_by_default",
    "transcript_cache_threads",
    "transcript_cache_messages",
    "message_index_bytes",
});

inline bool is_allowed(std::string_view key) {
    for (std::string_view k : kAllowed)
        if (k == key) return true;
    return false;
}

inline std::string export_path(std::string_view dir) {
    std::string out(dir);
    if (!out.empty() && out.back() != '/') out += '/';
    out += kFileName;
    return out;
}

inline nlohmann::json envelope(const nlohmann::json& settingsFile, std::string_view exportedAt) {
    nlohmann::json settings = nlohmann::json::object();
    if (settingsFile.is_object())
        for (const auto& [k, v] : settingsFile.items())
            if (is_allowed(k)) settings[k] = v;
    return nlohmann::json{{"format", kFormat}, {"app", kApp}, {"exported_at", std::string(exportedAt)},
                          {"settings", settings}};
}

enum class Verdict { Ok, Empty, NotJsonObject, NotSettings, WrongFormat };

struct Extract {
    Verdict verdict = Verdict::NotSettings;
    nlohmann::json settings = nlohmann::json::object();
    std::vector<std::string> keys;
};

inline Extract extract(std::string_view text) {
    Extract out;
    std::size_t i = 0;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\n' || text[i] == '\r' || text[i] == '\t')) ++i;
    if (i >= text.size()) {
        out.verdict = Verdict::Empty;
        return out;
    }
    const nlohmann::json root = nlohmann::json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        out.verdict = Verdict::NotJsonObject;
        return out;
    }
    const nlohmann::json* body = &root;
    if (root.contains("settings") && root["settings"].is_object()) {
        if (root.contains("format") && (!root["format"].is_number_integer() || root["format"].get<int>() != kFormat)) {
            out.verdict = Verdict::WrongFormat;
            return out;
        }
        if (root.contains("app") && (!root["app"].is_string() || root["app"].get<std::string>() != kApp)) {
            out.verdict = Verdict::NotSettings;
            return out;
        }
        body = &root["settings"];
    }
    for (const auto& [k, v] : body->items())
        if (is_allowed(k)) {
            out.settings[k] = v;
            out.keys.push_back(k);
        }
    out.verdict = out.keys.empty() ? Verdict::NotSettings : Verdict::Ok;
    return out;
}

inline std::string_view reason(Verdict v) {
    switch (v) {
        case Verdict::Ok: return "";
        case Verdict::Empty: return "the file is empty";
        case Verdict::NotJsonObject: return "not a JSON object";
        case Verdict::NotSettings: return "no Hanabi settings in it";
        case Verdict::WrongFormat: return "a newer settings format than this build reads";
    }
    return "";
}

inline std::string preview_line(const std::vector<std::string>& keys, std::string_view fileLabel) {
    std::string out = std::to_string(keys.size()) + (keys.size() == 1 ? " setting" : " settings") + " from " +
                      std::string(fileLabel) + ": ";
    for (std::size_t i = 0; i < keys.size() && i < 4; ++i) {
        if (i > 0) out += ", ";
        out += keys[i];
    }
    if (keys.size() > 4) out += " and " + std::to_string(keys.size() - 4) + " more";
    out += ". Apply replaces those; everything else stays.";
    return out;
}

// One line of the preview: what this Mac holds, what the file would put
// there, and whether that replaces a choice or adds one nobody made here.
// Values are spelled short -- a shortcut map is not a sentence anyone reads
// in a preview, so it says how much it carries instead.
struct Change {
    std::string key;
    std::string current;
    std::string incoming;
    bool replace = false;
};

inline std::string short_value(const nlohmann::json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_boolean()) return v.get<bool>() ? "on" : "off";
    if (v.is_number()) return v.dump();
    if (v.is_object()) return std::to_string(v.size()) + " entries";
    if (v.is_array()) return std::to_string(v.size()) + " items";
    return "nothing";
}

inline std::vector<Change> changes(const nlohmann::json& current,
                                   const nlohmann::json& incoming) {
    std::vector<Change> out;
    for (const auto& [k, v] : incoming.items()) {
        if (!is_allowed(k)) continue;
        const bool held = current.is_object() && current.contains(k);
        if (held && current[k] == v) continue;  // already says it
        out.push_back({k, held ? short_value(current[k]) : std::string(),
                       short_value(v), held});
    }
    return out;
}

inline nlohmann::json merge(nlohmann::json current, const nlohmann::json& incoming) {
    if (!current.is_object()) current = nlohmann::json::object();
    for (const auto& [k, v] : incoming.items())
        if (is_allowed(k)) current[k] = v;
    return current;
}

}
