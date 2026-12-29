#include "settings.h"
#include "ui/experiments.h"
#include "ui/inbox_triage.h"
#include "ui/settings_transfer.h"
#include "ui/font_plan.h"
#include "ui/transcript_display.h"
#include "ui/settings_keys.h"
#include "text_zoom.h"
#include "line_spacing.h"
#include "util/acknowledged.h"
#include "util/prof.h"
#include "ecs/redact_secrets.h"
#include <branding.h>

#include <afterhours/src/plugins/files.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

#include "../vendor/nlohmann/json.hpp"

using json = nlohmann::json;

namespace {

// The maps that grow with years of reading, written straight to bytes.
// Building them as nlohmann values first allocated a tree node and two
// strings for every read cursor, then walked that tree again to dump
// it; at the click sweep's 5,400 entries that was most of a settings
// write, and the write still lands inside whichever frame follows a
// burst of typing. The shape is the dump's own -- two-space indent,
// keys in map order -- so the file a person opens hasn't changed.
void json_string(std::string& out, std::string_view value) {
    // Ids and keys, almost always: nothing to escape, so the string
    // goes in as one append rather than a switch a byte.
    bool plain = true;
    for (const unsigned char c : value)
        if (c < 0x20 || c == '"' || c == '\\') { plain = false; break; }
    if (plain) {
        out.push_back('"');
        out += value;
        out.push_back('"');
        return;
    }
    out.push_back('"');
    for (const unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

template <typename Map, typename Value>
void json_map(std::string& out, const char* key, const Map& map,
              Value&& value) {
    out += ",\n  \"";
    out += key;
    out += "\": ";
    if (map.empty()) {
        out += "{}";
        return;
    }
    out += "{\n";
    bool first = true;
    for (const auto& [k, v] : map) {
        if (!first) out += ",\n";
        first = false;
        out += "    ";
        json_string(out, k);
        out += ": ";
        value(out, v);
    }
    out += "\n  }";
}

// One key at a time, which is the whole point. nlohmann's own value()
// throws when a key exists with the wrong type, and the loader used to
// catch that around the entire file -- so a hand-edited text_scale that
// said "enormous" didn't just lose the text size, it lost every setting
// the loader hadn't reached yet, in file order, with nothing on screen
// saying so. Here a key that can't be read records what it needed and
// answers the fallback, and the loader walks on to its neighbours.
struct Loader {
    const json& j;
    std::vector<Settings::DroppedKey>& dropped;

    void drop(std::string key, const char* problem) {
        for (const auto& d : dropped)
            if (d.key == key) return;
        dropped.push_back({std::move(key), problem});
    }

    template <typename T>
    T read(const json& obj, const char* key, T fallback,
           const std::string& report) {
        const auto at = obj.find(key);
        if (at == obj.end()) return fallback;
        const json& v = *at;
        if constexpr (std::is_same_v<T, bool>) {
            if (v.is_boolean()) return v.get<bool>();
            drop(report, "needs true or false");
        } else if constexpr (std::is_same_v<T, std::string>) {
            if (v.is_string()) return v.get<std::string>();
            drop(report, "needs text");
        } else if constexpr (std::is_floating_point_v<T>) {
            if (v.is_number()) return v.get<T>();
            drop(report, "needs a number");
        } else {
            // A whole number that fits. A float where a count belongs is
            // a typo worth naming, and a value past the field's range
            // would truncate into a different setting entirely.
            if (v.is_number_unsigned()) {
                const auto n = v.get<std::uint64_t>();
                if (n <= static_cast<std::uint64_t>(
                             std::numeric_limits<T>::max()))
                    return static_cast<T>(n);
            } else if (v.is_number_integer()) {
                const auto n = v.get<std::int64_t>();
                if (n >= static_cast<std::int64_t>(
                             std::numeric_limits<T>::min()) &&
                    (std::is_unsigned_v<T> ||
                     n <= static_cast<std::int64_t>(
                              std::numeric_limits<T>::max())) &&
                    (!std::is_unsigned_v<T> || n >= 0))
                    return static_cast<T>(n);
            }
            drop(report, "needs a whole number");
        }
        return fallback;
    }

    template <typename T>
    T value(const char* key, T fallback) {
        return read(j, key, std::move(fallback), key);
    }

    // A field inside a record. The record's key is what Settings names,
    // and the fallback is what lets the rest of the record -- and every
    // record beside it -- load.
    template <typename T>
    T nested(const json& obj, const char* top, const char* key, T fallback) {
        return read(obj, key, std::move(fallback), top);
    }

    enum class Shape { Array, Object, Text, Boolean, Integer };
    bool shape(const char* key, Shape want) {
        const auto at = j.find(key);
        if (at == j.end()) return false;
        const bool ok = want == Shape::Array ? at->is_array()
                        : want == Shape::Object ? at->is_object()
                        : want == Shape::Text ? at->is_string()
                        : want == Shape::Boolean ? at->is_boolean()
                                                 : at->is_number_integer();
        if (!ok)
            drop(key, want == Shape::Array ? "needs a list"
                      : want == Shape::Object ? "needs an object"
                      : want == Shape::Text ? "needs text"
                      : want == Shape::Boolean ? "needs true or false"
                                               : "needs a whole number");
        return ok;
    }
};

}  // namespace

Settings::Settings() {}
Settings::~Settings() {}

std::string Settings::get_settings_path() const {
    // afterhours' get_config_path() already returns a per-app config dir
    // (it appends the app name, e.g. .../Application Support/hanabi). Only add
    // our own "hanabi" subdir when falling back to the bare cwd, otherwise we'd
    // nest as .../hanabi/hanabi and settings would silently never load.
    auto configDir = afterhours::files::get_config_path();
    if (configDir.empty()) {
        configDir = std::filesystem::current_path() /
                    product_branding::kStorageName;
    }
    std::error_code ec;
    std::filesystem::create_directories(configDir, ec);
    return (configDir / "settings.json").string();
}

bool Settings::load_save_file() {
    if (save_pending_ && !write_save_file_now(std::chrono::steady_clock::now()))
        return false;
    return load_save_file_from_disk();
}

bool Settings::load_save_file_from_disk() {
    std::ifstream in(get_settings_path());
    if (!in.good()) { load_problem_.clear(); return false; }
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        // Syntax, not a key: there's no honest way to apply half of it,
        // so nothing moves and Settings says the file wouldn't parse.
        load_problem_ = "settings.json wouldn't parse, so nothing in it was applied.";
        return false;
    }
    load_problem_.clear();
    apply_settings_json(j);
    return true;
}

void Settings::apply_settings_json(const json& j) {
    dropped_keys_.clear();
    Loader load{j, dropped_keys_};
    // Another build's keys, kept whole. Erasing them on the first save
    // here would make running an older copy once a one-way trip.
    unknown_keys_.clear();
    json unknown = json::object();
    for (const auto& [k, v] : j.items())
        if (!hanabi::settings_keys::known_top_level(k)) {
            unknown_keys_.push_back(k);
            unknown[k] = v;
        }
    unknown_keys_json_ = unknown.empty() ? std::string() : unknown.dump();
    {
        window_width_ = load.value("window_width", window_width_);
        window_height_ = load.value("window_height", window_height_);
        last_session_ = load.value("last_session", last_session_);
        active_tab_ = load.value("active_tab", active_tab_);
        theme_ = load.value("theme", theme_);
        station_layout_ = load.value("station_layout", station_layout_);
        workspaces_json_ = load.value("workspaces_json", workspaces_json_);
        split_open_ = load.value("split_open", split_open_);
        split_ratio_ =
            hanabi::clamp_split_ratio(load.value("split_ratio", split_ratio_));
        const bool hasExplicitSplitFocus =
            load.shape("split_focused_pane", Loader::Shape::Integer);
        split_focused_pane_ =
            hasExplicitSplitFocus
                ? std::clamp(j["split_focused_pane"].get<int>(), 0, 1)
                : 0;
        split_panes_[0].clear();
        split_panes_[1].clear();
        if (load.shape("split_panes", Loader::Shape::Array)) {
            const auto& arr = j["split_panes"];
            for (size_t i = 0; i < 2 && i < arr.size(); ++i)
                if (arr[i].is_string())
                    split_panes_[i] = arr[i].get<std::string>();
        }
        if (!hasExplicitSplitFocus) {
            const bool leftMatches =
                !active_tab_.empty() && split_panes_[0] == active_tab_;
            const bool rightMatches =
                !active_tab_.empty() && split_panes_[1] == active_tab_;
            if (leftMatches != rightMatches)
                split_focused_pane_ = rightMatches ? 1 : 0;
        }
        font_choice_ = hanabi::normalize_font_choice(
            load.value("font", font_choice_));
        font_weight_ = hanabi::normalize_font_weight(
            load.value("font_weight", font_weight_));
        accent_choice_ = load.value("theme_accent", accent_choice_);
        background_ = load.value("background", background_);
        background_dim_ = load.value("background_dim", background_dim_);
        background_color_ = load.value("background_color", background_color_);
        background_photo_ = load.value("background_photo", background_photo_);
        highlight_choice_ = load.value("theme_highlight", highlight_choice_);
        settings_pane_ = load.value("settings_pane", settings_pane_);
        backend_endpoint_ = load.value("backend_endpoint", backend_endpoint_);
        web_panel_ = load.value("web_panel", web_panel_);
        restore_tabs_ = load.value("restore_tabs", restore_tabs_);
        seen_welcome_ = load.value("seen_welcome", true);
        preview_tabs_ = load.value("preview_tabs", preview_tabs_);
        confirm_quit_ = load.value("confirm_quit", confirm_quit_);
        quit_mode_ = load.value("quit_shortcut_mode", std::string());
        escape_stops_ = load.value("escape_stops", escape_stops_);
        inbox_triage_ = load.value("inbox_triage", inbox_triage_);
        send_chords_ = load.value("send_chords", send_chords_);
        if (const std::string m = load.value("apply_mode", apply_mode_);
            m == "after_tool_round" || m == "end_of_turn" || m == "interrupt")
            apply_mode_ = m;
        experiments_.clear();
        if (load.shape("experiments", Loader::Shape::Object))
            for (const auto& [k, v] : j["experiments"].items()) {
                if (v.is_boolean()) experiments_[k] = v.get<bool>();
                else load.drop("experiments." + k, "needs true or false");
            }
        // Send chords predates the registry and kept its own key. The
        // registry's key wins once it exists; until then the old key is the
        // choice, so moving the switch to Labs cannot reset a reader.
        if (const auto at = experiments_.find("sendChords"); at != experiments_.end())
            send_chords_ = at->second;
        changed_file_rows_ = load.value("changed_file_rows", changed_file_rows_);
        diff_cards_ = load.value("diff_cards", diff_cards_);
        if (const std::string v = load.value("diff_layout", diff_layout_);
            v == "stacked" || v == "split")
            diff_layout_ = v;
        if (const std::string v = load.value("diff_colors", diff_colors_);
            v == "red_green" || v == "blue_orange")
            diff_colors_ = v;
        diff_hide_whitespace_ =
            load.value("diff_hide_whitespace", diff_hide_whitespace_);
        triage_bindings_.clear();
        if (load.shape("triage_bindings", Loader::Shape::Object))
            for (const auto& [k, v] : j["triage_bindings"].items())
                if (v.is_string()) triage_bindings_[k] = v.get<std::string>();
        triage_enabled_.clear();
        if (load.shape("triage_enabled", Loader::Shape::Object))
            for (const auto& [k, v] : j["triage_enabled"].items())
                if (v.is_boolean()) triage_enabled_[k] = v.get<bool>();
        text_scale_ = hanabi::text_zoom::sanitize(load.value("text_scale", text_scale_));
        user_text_scale_ =
            hanabi::text_zoom::sanitize(load.value("user_text_scale", user_text_scale_));
        assistant_text_scale_ =
            hanabi::text_zoom::sanitize(load.value("assistant_text_scale", assistant_text_scale_));
        line_spacing_ = hanabi::line_spacing::clamp(load.value("line_spacing", line_spacing_));
        pane_focus_ring_ = load.value("pane_focus_ring", pane_focus_ring_);
        double_click_tab_handle_zoom_ =
            load.value("double_click_tab_handle_zoom", double_click_tab_handle_zoom_);
        pane_zoom_path_ = load.value("pane_zoom_path", pane_zoom_path_);
        pane_ring_strength_ = hanabi::clamp_pane_ring_strength_percent(
            load.value("pane_ring_strength", pane_ring_strength_));
        load_earlier_automatically_ = load.value("load_earlier_automatically", load_earlier_automatically_);
        pin_prompt_at_top_ = load.value("pin_prompt_at_top", pin_prompt_at_top_);
        broadcast_mode_ = load.value("broadcast_mode", broadcast_mode_);
        hanabi::redact::set_broadcast_mode(broadcast_mode_);
        jump_to_latest_ = load.value("jump_to_latest", jump_to_latest_);
        show_minimap_ = load.value("show_minimap", show_minimap_);
        minimap_hidden_marks_ =
            load.value("minimap_hidden_marks", minimap_hidden_marks_);
        user_font_ = load.value("user_font", user_font_);
        assistant_font_ = load.value("assistant_font", assistant_font_);
        // Absent means unset here, not "keep whatever is in memory", so
        // undoing an import to a file that predates these rows restores
        // the defaults those rows would have shown.
        user_font_weight_ = hanabi::normalize_side_font_weight(
            load.shape("user_font_weight", Loader::Shape::Text)
                ? j["user_font_weight"].get<std::string>()
                : std::string());
        assistant_font_weight_ = hanabi::normalize_side_font_weight(
            load.shape("assistant_font_weight", Loader::Shape::Text)
                ? j["assistant_font_weight"].get<std::string>()
                : std::string());
        code_font_ = hanabi::normalize_code_font(
            load.shape("code_font", Loader::Shape::Text)
                ? j["code_font"].get<std::string>()
                : std::string());
        {
            const int stored = load.shape("code_font_size", Loader::Shape::Integer)
                                   ? j["code_font_size"].get<int>()
                                   : 0;
            code_font_size_ =
                stored <= 0 ? 0 : hanabi::fonts::resolve_code_points(stored);
        }
        // This file existed, so this install did too. Kinds it does not
        // name keep the on they always had here; only a reader with no file
        // at all gets the fresh-install default (settings.h).
        notify_finished_ = notify_blocked_ = notify_waiting_ = notify_updates_ = true;
        kinds_on_by_default_ = true;
        notifications_enabled_ =
            load.value("notifications_enabled", notifications_enabled_);
        run_chime_ = load.value("run_chime", run_chime_);
        notify_subagents_ = load.value("notify_subagents", notify_subagents_);
        notify_finished_ = load.value("notify_finished", notify_finished_);
        notify_blocked_ = load.value("notify_blocked", notify_blocked_);
        notify_waiting_ = load.value("notify_waiting", notify_waiting_);
        notify_updates_ = load.value("notify_updates", notify_updates_);
        spoken_alerts_ = load.value("spoken_alerts", spoken_alerts_);
        spoken_blocked_ = load.value("spoken_blocked", spoken_blocked_);
        spoken_waiting_ = load.value("spoken_waiting", spoken_waiting_);
        spoken_finished_ = load.value("spoken_finished", spoken_finished_);
        run_music_ = load.value("run_music", run_music_);
        dock_badge_ = load.value("dock_badge", dock_badge_);
        menu_bar_counts_ = load.value("menu_bar_counts", menu_bar_counts_);
        before_quiet_.reset();
        if (load.shape("notifications_before_quiet", Loader::Shape::Object)) {
            const auto& q = j["notifications_before_quiet"];
            before_quiet_ = hanabi::notification_prefs::Prefs{
                load.nested(q, "notifications_before_quiet", "show", true), load.nested(q, "notifications_before_quiet", "blocked", false),
                load.nested(q, "notifications_before_quiet", "waiting", false), load.nested(q, "notifications_before_quiet", "finished", false),
                load.nested(q, "notifications_before_quiet", "updates", false), load.nested(q, "notifications_before_quiet", "chime", false),
                load.nested(q, "notifications_before_quiet", "spoken", false)};
        }
        finish_watches_.clear();
        if (load.shape("finish_watches", Loader::Shape::Array))
            for (const auto& v : j["finish_watches"])
                if (v.is_string() && !v.get<std::string>().empty())
                    finish_watches_.insert(v.get<std::string>());
        spotlight_indexing_ = load.value("spotlight_indexing", spotlight_indexing_);
        send_usage_data_ = load.value("send_usage_data", send_usage_data_);
        export_dir_ = load.value("export_dir", export_dir_);
        sidebar_collapsed_ = load.value("sidebar_collapsed", sidebar_collapsed_);
        cache_cap_bytes_ = load.value("cache_cap_bytes", cache_cap_bytes_);
        transcript_cache_threads_ = hanabi::transcript_cache_limits::clamp_threads(
            load.value("transcript_cache_threads",
                    hanabi::transcript_cache_limits::kDefaultThreads));
        transcript_cache_messages_ = hanabi::transcript_cache_limits::clamp_messages(
            load.value("transcript_cache_messages",
                    hanabi::transcript_cache_limits::kDefaultMessages));
        message_index_bytes_ = hanabi::message_index_limits::normalize(
            load.value("message_index_bytes",
                    hanabi::message_index_limits::kDefaultBytes));
        yap_level_ = load.value("yap_level", yap_level_);
        auto_archive_days_ = load.value("auto_archive_days", auto_archive_days_);
        auto_settle_idle_ = load.value("auto_settle_idle", false);
        ++settlement_revision_;
        auto_settle_days_ = hanabi::settlement::clamped_days(
            load.value("auto_settle_days", hanabi::settlement::kDefaultIdleDays));
        notification_sound_ =
            load.value("notification_sound", notification_sound_);
        show_timestamps_ = load.value("show_timestamps", show_timestamps_);
        mark_status_ = load.value("mark_status", mark_status_);
        mark_pin_ = load.value("mark_pin", mark_pin_);
        mark_muted_bell_ = load.value("mark_muted_bell", mark_muted_bell_);
        mark_archive_ = load.value("mark_archive", mark_archive_);
        // Before the split the age rode show_timestamps; inherit it once.
        mark_last_updated_ = load.value("mark_last_updated", show_timestamps_);
        mark_subagent_total_ = load.value("mark_subagent_total", mark_subagent_total_);
        mark_working_subagents_ = load.value("mark_working_subagents", mark_working_subagents_);
        bare_replies_ = load.value("bare_replies", bare_replies_);
        find_newest_first_ = load.value("find_newest_first", find_newest_first_);
        auto_name_threads_ = load.value("auto_name_threads", auto_name_threads_);
        sort_order_ = load.value("session_sort_order", std::string("activity"));
        if (sort_order_ != "oldest" && sort_order_ != "newest") sort_order_ = "activity";
        artifacts_scope_ = load.value("artifacts_scope", std::string("open")) == "mac"
                               ? "mac" : "open";
        artifacts_sort_ = load.value("artifacts_sort", std::string("newest"));
        artifacts_kinds_ = load.value("artifacts_kinds", std::string());
        pins_migrated_version_ = load.value("pins_migrated_to_web", pins_migrated_version_);
        account_autocompact_ = load.value("account_autocompact", 0);
        if (account_autocompact_ < 25 || account_autocompact_ > 90) account_autocompact_ = 0;
        capture_hotkey_enabled_ = load.value("capture_hotkey", capture_hotkey_enabled_);
        capture_app_text_ = load.value("capture_app_text", capture_app_text_);
        // Strictly a JSON true: anything else (absent, a number, a string)
        // is the default, the browser.
        native_diffs_chosen_ =
            load.shape("native_diff_companion", Loader::Shape::Boolean);
        native_diffs_ = native_diffs_chosen_ && j["native_diff_companion"].get<bool>();
        tasks_in_companion_ = load.value("tasks_in_companion", tasks_in_companion_);
        open_items_in_ = load.value("open_items_in", open_items_in_);
        if (open_items_in_ != "overlay" && open_items_in_ != "browser") open_items_in_ = "split";
        companions_json_ = load.value("companions_json", companions_json_);
        store_urls_.clear();
        if (load.shape("store_urls", Loader::Shape::Array))
            for (const auto& e : j["store_urls"])
                if (e.is_string() && store_urls_.size() < 32)
                    store_urls_.push_back(e.get<std::string>());
        plugin_installs_json_ = load.value("plugin_installs_json", plugin_installs_json_);
        plugin_storage_json_ = load.value("plugin_storage_json", plugin_storage_json_);
        {
            const std::string g = load.value("session_grouping", std::string("space"));
            session_grouping_ =
                (g == "folder" || g == "status" || g == "flat" || g == "origin" || g == "node")
                    ? g
                    : std::string("space");
        }
        only_ungrouped_ = load.value("only_ungrouped", false);
        icon_set_ = load.value("icon_set", std::string("normal")) == "faces" ? "faces" : "normal";
        templates_.clear();
        if (load.shape("composer_templates", Loader::Shape::Array))
            for (const auto& e : j["composer_templates"]) {
                if (!e.is_object()) continue;
                hanabi::templates::Template t{load.nested(e, "composer_templates", "name", std::string()),
                                              load.nested(e, "composer_templates", "text", std::string())};
                // A hand-edited file is held to the same rules as the pane,
                // except the built-in check (the verb list is the app's).
                if (hanabi::templates::refusal(t.name, t.text, templates_, {}).empty())
                    templates_.push_back(std::move(t));
            }
        launch_setups_.clear();
        if (load.shape("launch_setups", Loader::Shape::Array))
            for (const auto& e : j["launch_setups"]) {
                if (!e.is_object() || load.nested(e, "launch_setups", "name", std::string()).empty()) continue;
                LaunchSetup x;
                x.name = load.nested(e, "launch_setups", "name", std::string());
                x.model = load.nested(e, "launch_setups", "model", std::string());
                x.effort = load.nested(e, "launch_setups", "effort", std::string());
                x.harness = load.nested(e, "launch_setups", "harness", std::string());
                x.selection = load.nested(e, "launch_setups", "selection", std::string());
                x.space = load.nested(e, "launch_setups", "space", std::string());
                x.folder = load.nested(e, "launch_setups", "folder", std::string());
                if (e.contains("nodes") && e["nodes"].is_array())
                    for (const auto& n : e["nodes"])
                        if (n.is_string()) x.nodes.push_back(n.get<std::string>());
                x.fast = load.nested(e, "launch_setups", "fast", false);
                x.sensitive = std::clamp(load.nested(e, "launch_setups", "sensitive", 0), 0, 2);
                launch_setups_.push_back(std::move(x));
            }
        slash_usage_.clear();
        if (load.shape("slash_usage", Loader::Shape::Object))
            for (const auto& [k, v] : j["slash_usage"].items())
                if (v.is_object())
                    slash_usage_[k] = {load.nested(v, "slash_usage", "score", 0.0), load.nested(v, "slash_usage", "updated", std::int64_t{0})};
        context_detail_ = load.value("context_detail", context_detail_);
        disclosure_chips_open_ =
            load.value("disclosure_chips_open", disclosure_chips_open_);
        chip_subagents_ = load.value("chip_subagents", true);
        chip_nodes_ = load.value("chip_nodes", true);
        chip_model_ = load.value("chip_model", true);
        chip_context_ = load.value("chip_context", true);
        chip_skills_ = load.value("chip_skills", true);
        chip_changes_ = load.value("chip_changes", true);
        chip_plan_ = load.value("chip_plan", true);
        thinking_open_by_default_ = load.value("thinking_open_by_default", false);
        deliveries_open_by_default_ =
            load.value("deliveries_open_by_default", false);
        {
            // Fit to pane is the default (the reference, D123456789): only a
            // width the reader CHOSE is kept. A choice made in Settings is
            // stored under transcript_width_choice. The older key was written
            // on every save, so its "comfortable" cannot tell a choice from
            // the old default and reads as unset; its "wide" and "full" were
            // always choices and are kept.
            std::string tw;
            if (load.shape("transcript_width_choice", Loader::Shape::Text)) {
                tw = j["transcript_width_choice"].get<std::string>();
                transcript_width_chosen_ = true;
            } else {
                const std::string legacy = load.value("transcript_width", std::string());
                if (legacy == "wide" || legacy == "full") {
                    tw = legacy;
                    transcript_width_chosen_ = true;
                }
            }
            if (tw != "fit" && tw != "comfortable" && tw != "wide" && tw != "full") {
                tw = "fit";
                transcript_width_chosen_ = false;
            }
            transcript_width_ = tw;
        }
        theme_rotate_secs_ = load.value("theme_rotate_secs", theme_rotate_secs_);
        show_finished_subagents_ =
            load.value("show_finished_subagents", show_finished_subagents_);
        subagent_sidebar_open_ =
            load.value("subagent_sidebar_open", subagent_sidebar_open_);
        show_date_dividers_ =
            load.value("show_date_dividers", show_date_dividers_);
        show_reasoning_ = load.value("show_reasoning", show_reasoning_);
        fold_long_messages_ =
            load.value("fold_long_messages", fold_long_messages_);
        compress_runs_ = load.value("compress_runs", compress_runs_);
        tool_calls_in_chat_ = std::string(hanabi::transcript_display::tools_id(
            hanabi::transcript_display::tools_from(
                load.value("tool_calls_in_chat", tool_calls_in_chat_))));
        response_streaming_ = std::string(hanabi::transcript_display::streaming_id(
            hanabi::transcript_display::streaming_from(
                load.value("response_streaming", response_streaming_))));
        fold_background_updates_ =
            load.value("fold_background_updates", fold_background_updates_);
        render_math_ = load.value("render_math", render_math_);
        open_at_last_message_ =
            load.value("open_at_last_message", open_at_last_message_);
        quiet_start_minutes_ =
            load.value("quiet_start_minutes", quiet_start_minutes_);
        quiet_end_minutes_ = load.value("quiet_end_minutes", quiet_end_minutes_);
        memory_backend_ = load.value("memory_backend", memory_backend_);
        default_model_ = load.value("default_model", default_model_);
        default_effort_ = load.value("default_effort", default_effort_);
        set_send_key(load.value("send_key", send_key_));
        custom_shortcuts_.fill(std::nullopt);
        shortcut_off_.fill(false);
        custom_globals_.fill(std::nullopt);
        global_off_.fill(false);
        if (load.shape("global_shortcuts", Loader::Shape::Object))
            for (const auto& item : hanabi::globals::kDefinitions) {
                const auto at =
                    j["global_shortcuts"].find(std::string(item.key));
                if (at == j["global_shortcuts"].end() || !at->is_string())
                    continue;
                const auto parsed =
                    hanabi::shortcuts::parse(at->get<std::string>());
                if (!parsed.has_value()) continue;
                if (*parsed != item.shortcut)
                    custom_globals_[hanabi::globals::index(item.slot)] =
                        *parsed;
            }
        if (load.shape("global_shortcuts_off", Loader::Shape::Array))
            for (const auto& e : j["global_shortcuts_off"])
                if (e.is_string())
                    for (const auto& item : hanabi::globals::kDefinitions)
                        if (e.get<std::string>() == std::string(item.key))
                            global_off_[hanabi::globals::index(item.slot)] =
                                true;
        if (load.shape("shortcuts_off", Loader::Shape::Array))
            for (const auto& e : j["shortcuts_off"])
                if (e.is_string())
                    for (const auto& item : hanabi::shortcuts::kDefinitions)
                        if (e.get<std::string>() == std::string(item.key))
                            shortcut_off_[hanabi::shortcuts::index(
                                item.command)] = true;
        auto loaded_shortcuts = hanabi::shortcuts::defaults();
        if (load.shape("shortcuts", Loader::Shape::Object)) {
            for (const auto& item : hanabi::shortcuts::kDefinitions) {
                const auto at = j["shortcuts"].find(std::string(item.key));
                if (at == j["shortcuts"].end() || !at->is_string()) continue;
                const auto parsed =
                    hanabi::shortcuts::parse(at->get<std::string>());
                if (!parsed.has_value()) continue;
                const auto result = hanabi::shortcuts::validate(
                    item.command, *parsed, loaded_shortcuts);
                if (!result.ok) continue;
                loaded_shortcuts[hanabi::shortcuts::index(item.command)] = *parsed;
                if (*parsed != item.shortcut)
                    custom_shortcuts_[hanabi::shortcuts::index(item.command)] =
                        *parsed;
            }
        }
        keybinding_rules_.clear();
        keybinding_warnings_.clear();
        keybindings_json_.clear();
        if (j.contains("keybindings")) {
            keybindings_json_ = j["keybindings"].dump();
            if (!j["keybindings"].is_array()) {
                keybinding_warnings_.push_back(
                    "Keybindings were ignored: they need to be a list of rules.");
            } else {
                std::vector<hanabi::keybindings::RawRule> raw;
                for (const auto& entry : j["keybindings"]) {
                    hanabi::keybindings::RawRule rule;
                    if (!entry.is_object())
                        rule.problem = "it isn't an object with a key and a command.";
                    else if (!entry.contains("key") || !entry["key"].is_string() ||
                             !entry.contains("command") ||
                             !entry["command"].is_string())
                        rule.problem = "it needs a key and a command, both written out.";
                    else if (entry.contains("when") && !entry["when"].is_string())
                        rule.problem = "its when clause needs to be written out.";
                    else {
                        rule.key = entry["key"].get<std::string>();
                        rule.command = entry["command"].get<std::string>();
                        if (entry.contains("when"))
                            rule.when = entry["when"].get<std::string>();
                    }
                    raw.push_back(std::move(rule));
                }
                auto loaded = hanabi::keybindings::load_reader_rules(raw);
                keybinding_rules_ = std::move(loaded.rules);
                keybinding_warnings_ = std::move(loaded.warnings);
            }
        }
        ++shortcut_revision_;
        open_tabs_.clear();
        if (load.shape("open_tabs", Loader::Shape::Array)) {
            for (const auto& e : j["open_tabs"])
                if (e.is_string()) open_tabs_.push_back(e.get<std::string>());
        }
        tab_layout_.clear();
        if (load.shape("tab_layout", Loader::Shape::Object))
            tab_layout_ = j["tab_layout"].dump();
        pinned_tabs_.clear();
        if (load.shape("pinned_tabs", Loader::Shape::Array)) {
            for (const auto& e : j["pinned_tabs"])
                if (e.is_string()) pinned_tabs_.push_back(e.get<std::string>());
        }
        last_read_.clear();
        if (load.shape("last_read", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["last_read"].items())
                if (v.is_number_integer()) last_read_[k] = v.get<int64_t>();
        }
        read_seq_.clear();
        if (load.shape("read_seq", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["read_seq"].items())
                if (v.is_number_integer() && v.get<int64_t>() > 0) read_seq_[k] = v.get<int64_t>();
        }
        prune_last_read();
        tool_fold_.clear();
        if (load.shape("tool_fold", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["tool_fold"].items())
                if (v.is_number_integer()) tool_fold_[k] = v.get<int>();
        }
        starred_turns_.clear();
        if (load.shape("starred_turns", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["starred_turns"].items()) {
                if (!v.is_array()) continue;
                std::vector<std::string> ids;
                for (const auto& id : v)
                    if (id.is_string() && !id.get<std::string>().empty()) ids.push_back(id.get<std::string>());
                if (!ids.empty()) starred_turns_[k] = std::move(ids);
            }
        }
        appearance_file_applied_.clear();
        if (load.shape("appearance_file_applied", Loader::Shape::Object))
            for (const auto& [k, v] : j["appearance_file_applied"].items())
                if (v.is_string()) appearance_file_applied_[k] = v.get<std::string>();
        session_theme_.clear();
        if (load.shape("session_theme", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["session_theme"].items())
                if (v.is_string() && !v.get<std::string>().empty()) session_theme_[k] = v.get<std::string>();
        }
        thread_colours_ = load.value("thread_colours", thread_colours_);
        sound_override_.clear();
        if (load.shape("sound_override", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["sound_override"].items()) {
                if (v.is_number_integer() && v.get<int>() != 0)
                    sound_override_[k] = hanabi::session_sound::to_int(
                        hanabi::session_sound::from_int(v.get<int>()));
                else if (v.is_string())
                    if (const auto t = hanabi::session_sound::parse(v.get<std::string>());
                        t && *t != hanabi::session_sound::Tone::Inherit)
                        sound_override_[k] = hanabi::session_sound::to_int(*t);
            }
        }
        starred_ids_.clear();
        starred_set_.clear();
        if (load.shape("starred", Loader::Shape::Array)) {
            for (const auto& e : j["starred"])
                if (e.is_string()) starred_ids_.push_back(e.get<std::string>());
            starred_set_ = {starred_ids_.begin(), starred_ids_.end()};
        }
        archived_.clear();
        if (load.shape("archived", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["archived"].items())
                if (v.is_boolean()) archived_[k] = v.get<bool>();
        }
        thread_settlement_.clear();
        if (load.shape("thread_settlement", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["thread_settlement"].items()) {
                if (!v.is_object() || k.empty()) continue;
                hanabi::settlement::Record r;
                r.settled_at = load.nested(v, "thread_settlement", "settled_at", std::int64_t{0});
                r.settled_against = {load.nested(v, "thread_settlement", "settled_activity_at", std::int64_t{0}),
                                     load.nested(v, "thread_settlement", "settled_seq", std::int64_t{0})};
                r.kept_active_against = {
                    load.nested(v, "thread_settlement", "kept_active_activity_at", std::int64_t{0}),
                    load.nested(v, "thread_settlement", "kept_active_seq", std::int64_t{0})};
                r.auto_opt_out = load.nested(v, "thread_settlement", "auto_opt_out", false);
                // A hand-edited file can name anything. Negative stamps
                // and an empty record say nothing, so neither survives.
                if (r.settled_at < 0) r.settled_at = 0;
                if (!r.empty()) thread_settlement_[k] = r;
            }
        }
        muted_ids_.clear();
        muted_set_.clear();
        if (load.shape("muted", Loader::Shape::Array)) {
            for (const auto& e : j["muted"])
                if (e.is_string()) muted_ids_.push_back(e.get<std::string>());
            muted_set_ = {muted_ids_.begin(), muted_ids_.end()};
        }
        {
            hanabi::views::Loaded l = hanabi::views::load(j);
            saved_views_ = std::move(l.store);
            saved_views_unreadable_ = std::move(l.unreadable);
        }
        selected_view_ = load.value("selected_view", std::string());
        sidebar_panel_ = load.value("sidebar_panel", std::string("home"));
        show_hidden_sessions_ = load.value("show_hidden_sessions", false);
        hide_sessions_matching_ =
            load.value("hide_sessions_matching", std::string("^hide-this-session-"));
        needs_you_first_ = load.value("needs_you_first", false);
        search_content_ = load.value("search_content", true);
        search_include_subagents_ = load.value("search_include_subagents", false);
        search_include_settings_ = load.value("search_include_settings", false);
        search_include_archived_ = load.value("search_include_archived", true);
        search_panel_live_ = load.value("search_panel_live", false);
        collapsed_sections_.clear();
        if (load.shape("collapsed_sections", Loader::Shape::Array))
            for (const auto& e : j["collapsed_sections"])
                if (e.is_string()) collapsed_sections_.push_back(e.get<std::string>());
        expanded_parents_.clear();
        if (load.shape("expanded_parents", Loader::Shape::Array)) {
            for (const auto& e : j["expanded_parents"])
                if (e.is_string()) expanded_parents_.push_back(e.get<std::string>());
        }
        acknowledged_blocked_.clear();
        if (load.shape("acknowledged_blocked", Loader::Shape::Array)) {
            for (const auto& e : j["acknowledged_blocked"])
                if (e.is_string())
                    acknowledged_blocked_.push_back(e.get<std::string>());
        }
        collapsed_shelves_.clear();
        if (load.shape("collapsed_shelves", Loader::Shape::Array)) {
            for (const auto& e : j["collapsed_shelves"])
                if (e.is_string())
                    collapsed_shelves_.push_back(e.get<std::string>());
        }
        // The current look, once. December made the smoke the default and
        // an earlier change made semibold the emphasis, but both changed
        // only the in-code default -- and every save writes every key, so
        // an existing install carried "off" and "regular" explicitly and
        // never saw either. A stored old default can't tell a choice from
        // never choosing, which is the transcript-width rule above; the
        // marker is what makes this once, so choosing Off or Regular in
        // Settings afterwards sticks. Grouping isn't here: status versus
        // Space changes what the list means, not just how it looks.
        visual_migration_ = load.value("visual_migration", 0);
        if (visual_migration_ < 1) {
            if (background_ == "off") background_ = "smoke";
            if (font_weight_ == "regular") font_weight_ = "semibold";
            visual_migration_ = 1;
        }
        row_order_.clear();
        if (load.shape("row_order", Loader::Shape::Object)) {
            for (const auto& [k, v] : j["row_order"].items()) {
                if (!v.is_array()) continue;
                std::vector<std::string> ids;
                for (const auto& e : v)
                    if (e.is_string()) ids.push_back(e.get<std::string>());
                if (!ids.empty()) row_order_[k] = std::move(ids);
            }
        }
    }
    ++change_revision_;
}

void Settings::request_save() {
    ++change_revision_;
    if (!auto_save_enabled) return;
    const auto now = std::chrono::steady_clock::now();
    if (!save_pending_) {
        save_pending_ = true;
        save_first_pending_at_ = now;
    }
    // A failed write keeps its retry deadline. Letting each new change
    // pull the deadline back to the burst bound would turn a full disk
    // and a divider drag into a full serialise every frame.
    if (!save_failed_)
        save_due_at_ = save_due_after(save_first_pending_at_, now);
}

void Settings::drive_settings_save() {
    drive_settings_save_at(std::chrono::steady_clock::now());
}

void Settings::drive_settings_save_at(
    std::chrono::steady_clock::time_point now) {
    if (save_pending_ && now >= save_due_at_) (void)write_save_file_now(now);
}

void Settings::write_save_file() {
    (void)write_save_file_now(std::chrono::steady_clock::now());
}

json Settings::serialize_settings(bool include_big_maps) const {
    // Another build's keys go in first, so a key this build has since
    // learned always wins over the copy it preserved.
    json j = unknown_keys_json_.empty()
                 ? json::object()
                 : json::parse(unknown_keys_json_, nullptr, false);
    if (!j.is_object()) j = json::object();
    j["window_width"] = window_width_;
    j["window_height"] = window_height_;
    j["last_session"] = last_session_;
    j["open_tabs"] = open_tabs_;
    j["active_tab"] = active_tab_;
    j["pinned_tabs"] = pinned_tabs_;
    if (!tab_layout_.empty()) {
        json layout = json::parse(tab_layout_, nullptr, false);
        if (layout.is_object()) j["tab_layout"] = std::move(layout);
    }
    j["theme"] = theme_;
    j["station_layout"] = station_layout_;
    if (!workspaces_json_.empty()) j["workspaces_json"] = workspaces_json_;
    j["font"] = font_choice_;
    j["font_weight"] = font_weight_;
    j["theme_accent"] = accent_choice_;
    j["background"] = background_;
    j["visual_migration"] = visual_migration_;
    j["background_dim"] = background_dim_;
    j["background_color"] = background_color_;
    j["background_photo"] = background_photo_;
    j["theme_highlight"] = highlight_choice_;
    j["settings_pane"] = settings_pane_;
    if (!backend_endpoint_.empty()) j["backend_endpoint"] = backend_endpoint_;
    if (!web_panel_.empty()) j["web_panel"] = web_panel_;
    j["restore_tabs"] = restore_tabs_;
    j["seen_welcome"] = seen_welcome_;
    j["preview_tabs"] = preview_tabs_;
    j["confirm_quit"] = confirm_quit_;
    j["quit_shortcut_mode"] = std::string(
        hanabi::quit_confirmation::mode_name(get_quit_mode()));
    if (!keybindings_json_.empty())
        j["keybindings"] = json::parse(keybindings_json_, nullptr, false);
    j["escape_stops"] = escape_stops_;
    j["inbox_triage"] = inbox_triage_;
    j["send_chords"] = send_chords_;
    j["apply_mode"] = apply_mode_;
    j["experiments"] = experiments_;
    j["changed_file_rows"] = changed_file_rows_;
    j["diff_cards"] = diff_cards_;
    j["diff_layout"] = diff_layout_;
    j["diff_colors"] = diff_colors_;
    j["diff_hide_whitespace"] = diff_hide_whitespace_;
    j["triage_bindings"] = triage_bindings_;
    j["triage_enabled"] = triage_enabled_;
    j["text_scale"] = text_scale_;
    j["user_text_scale"] = user_text_scale_;
    j["assistant_text_scale"] = assistant_text_scale_;
    j["line_spacing"] = line_spacing_;
    j["pane_focus_ring"] = pane_focus_ring_;
    j["double_click_tab_handle_zoom"] = double_click_tab_handle_zoom_;
    if (!pane_zoom_path_.empty()) j["pane_zoom_path"] = pane_zoom_path_;
    j["pane_ring_strength"] = pane_ring_strength_;
    j["load_earlier_automatically"] = load_earlier_automatically_;
    j["pin_prompt_at_top"] = pin_prompt_at_top_;
    j["broadcast_mode"] = broadcast_mode_;
    j["jump_to_latest"] = jump_to_latest_;
    j["show_minimap"] = show_minimap_;
    j["minimap_hidden_marks"] = minimap_hidden_marks_;
    j["user_font"] = user_font_;
    j["assistant_font"] = assistant_font_;
    j["user_font_weight"] = user_font_weight_;
    j["assistant_font_weight"] = assistant_font_weight_;
    j["code_font"] = code_font_;
    j["code_font_size"] = code_font_size_;
    j["notifications_enabled"] = notifications_enabled_;
    j["run_chime"] = run_chime_;
    j["notify_subagents"] = notify_subagents_;
    j["notify_finished"] = notify_finished_;
    j["notify_blocked"] = notify_blocked_;
    j["notify_waiting"] = notify_waiting_;
    j["notify_updates"] = notify_updates_;
    j["spoken_alerts"] = spoken_alerts_;
    j["spoken_blocked"] = spoken_blocked_;
    j["spoken_waiting"] = spoken_waiting_;
    j["spoken_finished"] = spoken_finished_;
    j["run_music"] = run_music_;
    j["dock_badge"] = dock_badge_;
    j["menu_bar_counts"] = menu_bar_counts_;
    if (before_quiet_)
        j["notifications_before_quiet"] = {
            {"show", before_quiet_->show}, {"blocked", before_quiet_->blocked},
            {"waiting", before_quiet_->waiting},
            {"finished", before_quiet_->finished},
            {"updates", before_quiet_->updates}, {"chime", before_quiet_->chime},
            {"spoken", before_quiet_->spoken}};
    j["finish_watches"] = finish_watches_;
    j["spotlight_indexing"] = spotlight_indexing_;
    j["send_usage_data"] = send_usage_data_;
    j["export_dir"] = export_dir_;
    j["sidebar_collapsed"] = sidebar_collapsed_;
    j["cache_cap_bytes"] = cache_cap_bytes_;
    j["transcript_cache_threads"] = transcript_cache_threads_;
    j["transcript_cache_messages"] = transcript_cache_messages_;
    j["message_index_bytes"] = message_index_bytes_;
    j["yap_level"] = yap_level_;
    j["auto_archive_days"] = auto_archive_days_;
    j["auto_settle_idle"] = auto_settle_idle_;
    j["auto_settle_days"] = auto_settle_days_;
    {
        nlohmann::json records = nlohmann::json::object();
        for (const auto& [id, r] : thread_settlement_) {
            nlohmann::json one = nlohmann::json::object();
            if (r.settled_at > 0) {
                one["settled_at"] = r.settled_at;
                one["settled_activity_at"] = r.settled_against.at;
                one["settled_seq"] = r.settled_against.seq;
            }
            if (r.kept_active_against.known()) {
                one["kept_active_activity_at"] = r.kept_active_against.at;
                one["kept_active_seq"] = r.kept_active_against.seq;
            }
            if (r.auto_opt_out) one["auto_opt_out"] = true;
            if (!one.empty()) records[id] = std::move(one);
        }
        j["thread_settlement"] = std::move(records);
    }
    j["notification_sound"] = notification_sound_;
    j["show_timestamps"] = show_timestamps_;
    j["mark_status"] = mark_status_;
    j["mark_pin"] = mark_pin_;
    j["mark_muted_bell"] = mark_muted_bell_;
    j["mark_archive"] = mark_archive_;
    j["mark_last_updated"] = mark_last_updated_;
    j["mark_subagent_total"] = mark_subagent_total_;
    j["mark_working_subagents"] = mark_working_subagents_;
    j["bare_replies"] = bare_replies_;
    j["find_newest_first"] = find_newest_first_;
    j["auto_name_threads"] = auto_name_threads_;
    j["session_sort_order"] = sort_order_;
    j["artifacts_scope"] = artifacts_scope_;
    j["artifacts_sort"] = artifacts_sort_;
    j["artifacts_kinds"] = artifacts_kinds_;
    j["pins_migrated_to_web"] = pins_migrated_version_;
    if (account_autocompact_ != 0) j["account_autocompact"] = account_autocompact_;
    j["capture_hotkey"] = capture_hotkey_enabled_;
    j["capture_app_text"] = capture_app_text_;
    if (native_diffs_chosen_) j["native_diff_companion"] = native_diffs_;
    j["tasks_in_companion"] = tasks_in_companion_;
    j["open_items_in"] = open_items_in_;
    if (!companions_json_.empty()) j["companions_json"] = companions_json_;
    if (!store_urls_.empty()) j["store_urls"] = store_urls_;
    if (!plugin_installs_json_.empty()) j["plugin_installs_json"] = plugin_installs_json_;
    if (!plugin_storage_json_.empty()) j["plugin_storage_json"] = plugin_storage_json_;
    j["session_grouping"] = session_grouping_;
    j["only_ungrouped"] = only_ungrouped_;
    j["icon_set"] = icon_set_;
    {
        auto arr = nlohmann::json::array();
        for (const auto& t : templates_)
            arr.push_back({{"name", t.name}, {"text", t.text}});
        j["composer_templates"] = std::move(arr);
    }
    {
        auto arr = nlohmann::json::array();
        for (const auto& x : launch_setups_)
            arr.push_back({{"name", x.name}, {"model", x.model}, {"effort", x.effort},
                           {"harness", x.harness}, {"selection", x.selection},
                           {"space", x.space}, {"folder", x.folder}, {"nodes", x.nodes},
                           {"fast", x.fast}, {"sensitive", x.sensitive}});
        j["launch_setups"] = std::move(arr);
    }
    {
        auto obj = nlohmann::json::object();
        for (const auto& [k, v] : slash_usage_)
            obj[k] = {{"score", v.score}, {"updated", v.updated}};
        j["slash_usage"] = std::move(obj);
    }
    j["context_detail"] = context_detail_;
    j["disclosure_chips_open"] = disclosure_chips_open_;
    j["chip_subagents"] = chip_subagents_;
    j["chip_nodes"] = chip_nodes_;
    j["chip_model"] = chip_model_;
    j["chip_context"] = chip_context_;
    j["chip_skills"] = chip_skills_;
    j["chip_changes"] = chip_changes_;
    j["chip_plan"] = chip_plan_;
    j["thinking_open_by_default"] = thinking_open_by_default_;
    j["deliveries_open_by_default"] = deliveries_open_by_default_;
    if (transcript_width_chosen_) j["transcript_width_choice"] = transcript_width_;
    j["theme_rotate_secs"] = theme_rotate_secs_;
    j["show_finished_subagents"] = show_finished_subagents_;
    j["subagent_sidebar_open"] = subagent_sidebar_open_;
    j["show_date_dividers"] = show_date_dividers_;
    j["show_reasoning"] = show_reasoning_;
    j["fold_long_messages"] = fold_long_messages_;
    j["compress_runs"] = compress_runs_;
    j["tool_calls_in_chat"] = tool_calls_in_chat_;
    j["response_streaming"] = response_streaming_;
    j["fold_background_updates"] = fold_background_updates_;
    j["render_math"] = render_math_;
    j["open_at_last_message"] = open_at_last_message_;
    j["quiet_start_minutes"] = quiet_start_minutes_;
    j["quiet_end_minutes"] = quiet_end_minutes_;
    j["memory_backend"] = memory_backend_;
    j["default_model"] = default_model_;
    j["default_effort"] = default_effort_;
    j["send_key"] = send_key_;
    json shortcuts = json::object();
    for (const auto& item : hanabi::shortcuts::kDefinitions) {
        const auto& custom =
            custom_shortcuts_[hanabi::shortcuts::index(item.command)];
        if (custom.has_value())
            shortcuts[std::string(item.key)] =
                hanabi::shortcuts::serialize(*custom);
    }
    j["shortcuts"] = std::move(shortcuts);
    json shortcuts_off = json::array();
    for (const auto& item : hanabi::shortcuts::kDefinitions)
        if (shortcut_off_[hanabi::shortcuts::index(item.command)])
            shortcuts_off.push_back(std::string(item.key));
    j["shortcuts_off"] = std::move(shortcuts_off);
    json globals_json = json::object();
    json globals_off = json::array();
    for (const auto& item : hanabi::globals::kDefinitions) {
        const auto& custom = custom_globals_[hanabi::globals::index(item.slot)];
        if (custom.has_value())
            globals_json[std::string(item.key)] =
                hanabi::shortcuts::serialize(*custom);
        if (global_off_[hanabi::globals::index(item.slot)])
            globals_off.push_back(std::string(item.key));
    }
    j["global_shortcuts"] = std::move(globals_json);
    j["global_shortcuts_off"] = std::move(globals_off);
    j["split_open"] = split_open_;
    j["split_ratio"] = split_ratio_;
    j["split_focused_pane"] = split_focused_pane_;
    j["split_panes"] = {split_panes_[0], split_panes_[1]};
    j["starred"] = starred_ids_;
    j["muted"] = muted_ids_;
    j["collapsed_shelves"] = collapsed_shelves_;
    j["acknowledged_blocked"] = acknowledged_blocked_;
    j["expanded_parents"] = expanded_parents_;
    j["selected_view"] = selected_view_;
    j["sidebar_panel"] = sidebar_panel_;
    j["collapsed_sections"] = collapsed_sections_;
    j["show_hidden_sessions"] = show_hidden_sessions_;
    j["hide_sessions_matching"] = hide_sessions_matching_;
    j["needs_you_first"] = needs_you_first_;
    j["search_content"] = search_content_;
    j["search_include_subagents"] = search_include_subagents_;
    j["search_include_settings"] = search_include_settings_;
    j["search_include_archived"] = search_include_archived_;
    j["search_panel_live"] = search_panel_live_;
    hanabi::views::save(j, saved_views_, saved_views_unreadable_);
    j["appearance_file_applied"] = appearance_file_applied_;
    j["thread_colours"] = thread_colours_;
    if (include_big_maps) {
        j["archived"] = archived_;
        j["last_read"] = last_read_;
        j["read_seq"] = read_seq_;
        j["row_order"] = row_order_;
        j["session_theme"] = session_theme_;
        j["sound_override"] = sound_override_;
        j["starred_turns"] = starred_turns_;
        j["tool_fold"] = tool_fold_;
    }
    return j;
}

bool Settings::write_save_file_now(std::chrono::steady_clock::time_point now) {
    hanabi::prof::Scope _p("settings.write");
    // Explicit writes still go through; auto_save just gates the setters.
    json j = serialize_settings(false);
    // Through a temp file and a rename, the way the disk cache writes:
    // a crash during the one write a burst now makes shouldn't leave a
    // half-written file where a launch looks for every choice.
    const std::string path = get_settings_path();
    const std::string tmp = path + ".tmp";
    std::string why;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.good()) {
            why = std::strerror(errno);
        } else {
            std::string bytes = j.dump(2);
            bytes.reserve(bytes.size() +
                          (archived_.size() + last_read_.size() +
                           read_seq_.size() + row_order_.size() +
                           session_theme_.size() + sound_override_.size() +
                           starred_turns_.size() + tool_fold_.size()) *
                                  48 +
                              256);
            bytes.pop_back();  // the closing brace; the maps go inside it
            while (!bytes.empty() && bytes.back() == '\n') bytes.pop_back();
            // Spelled by hand: a write holds five thousand of these,
            // and snprintf a number was most of what was left in it.
            const auto number = [](std::string& text, auto v) {
                long long n = static_cast<long long>(v);
                if (n == 0) { text.push_back('0'); return; }
                char buf[24];
                int at = 24;
                const bool neg = n < 0;
                unsigned long long u =
                    neg ? 0ULL - static_cast<unsigned long long>(n)
                        : static_cast<unsigned long long>(n);
                while (u) {
                    buf[--at] = static_cast<char>('0' + u % 10);
                    u /= 10;
                }
                if (neg) buf[--at] = '-';
                text.append(buf + at, static_cast<std::size_t>(24 - at));
            };
            const auto words = [](std::string& text,
                                  const std::vector<std::string>& v) {
                if (v.empty()) { text += "[]"; return; }
                text += "[\n";
                bool first = true;
                for (const auto& w : v) {
                    if (!first) text += ",\n";
                    first = false;
                    text += "      ";
                    json_string(text, w);
                }
                text += "\n    ]";
            };
            json_map(bytes, "archived", archived_,
                     [](std::string& text, bool v) {
                         text += v ? "true" : "false";
                     });
            json_map(bytes, "last_read", last_read_, number);
            json_map(bytes, "read_seq", read_seq_, number);
            json_map(bytes, "row_order", row_order_, words);
            json_map(bytes, "session_theme", session_theme_,
                     [](std::string& text, const std::string& v) {
                         json_string(text, v);
                     });
            json_map(bytes, "sound_override", sound_override_, number);
            json_map(bytes, "starred_turns", starred_turns_, words);
            json_map(bytes, "tool_fold", tool_fold_, number);
            bytes += "\n}";
            out << bytes;
            out.flush();
            if (!out.good()) why = std::strerror(errno);
        }
    }
    if (why.empty()) {
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
        if (ec) why = ec.message();
    }
    if (!why.empty()) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        if (!save_failed_)
            std::fprintf(stderr, "[settings] couldn't write %s: %s\n",
                         path.c_str(), why.c_str());
        if (!save_pending_) save_first_pending_at_ = now;
        save_pending_ = true;
        save_failed_ = true;
        save_due_at_ = now + kSaveRetryDelay;
        return false;
    }
    save_pending_ = false;
    save_failed_ = false;
    ++save_writes_;
    return true;
}

// --- The settings chassis ---------------------------------------------------
//
// A row against a fresh store, and a row put back. Everything works on the
// serialised file rather than on a hand-written list of setters, because a
// setter list is exactly the kind of second table that drifts: the registry
// already says which paths a row owns, the serialiser already knows how
// each field is spelled, and the loader already knows how to read it back
// with its clamps and migrations. Reset is those three agreeing.

namespace {

const json* at_path(const json& j, std::string_view path) {
    const std::size_t dot = path.find('.');
    const auto at = j.find(std::string(path.substr(0, dot)));
    if (at == j.end()) return nullptr;
    if (dot == std::string_view::npos) return &*at;
    if (!at->is_object()) return nullptr;
    const auto inner = at->find(std::string(path.substr(dot + 1)));
    return inner == at->end() ? nullptr : &*inner;
}

void erase_path(json& j, std::string_view path) {
    const std::size_t dot = path.find('.');
    if (dot == std::string_view::npos) {
        j.erase(std::string(path));
        return;
    }
    const auto at = j.find(std::string(path.substr(0, dot)));
    if (at != j.end() && at->is_object())
        at->erase(std::string(path.substr(dot + 1)));
}

void set_path(json& j, std::string_view path, const json& value) {
    const std::size_t dot = path.find('.');
    if (dot == std::string_view::npos) {
        j[std::string(path)] = value;
        return;
    }
    json& parent = j[std::string(path.substr(0, dot))];
    if (!parent.is_object()) parent = json::object();
    parent[std::string(path.substr(dot + 1))] = value;
}

// What a path means when the file doesn't name it. Most keys are always
// written, so absence only happens where the store keeps "never chose"
// apart from a choice: an experiment nobody moved, a transcript width
// nobody picked, diffs nobody routed. Choosing the default on purpose
// shouldn't light a reset button, so comparison reads through to the
// value the app obeys.
std::optional<json> effective(const json& j, std::string_view path) {
    if (const json* v = at_path(j, path)) return *v;
    if (path.rfind("experiments.", 0) == 0) {
        const auto* c =
            hanabi::experiments::find(path.substr(std::string_view("experiments.").size()));
        if (c != nullptr) return json(c->defaultOn);
    }
    if (path == "transcript_width_choice") return json("fit");
    if (path == "native_diff_companion") return json(false);
    return std::nullopt;
}

}  // namespace

const std::vector<Settings::DroppedKey>& Settings::dropped_keys() const {
    return dropped_keys_;
}
const std::vector<std::string>& Settings::unknown_keys() const {
    return unknown_keys_;
}
const std::string& Settings::settings_load_problem() const {
    return load_problem_;
}

bool Settings::row_changed(std::string_view row) const {
    if (changed_cache_revision_ != change_revision_) {
        changed_cache_revision_ = change_revision_;
        changed_rows_.clear();
        const json current = serialize_settings(false);
        const Settings fresh;
        const json defaults = fresh.serialize_settings(false);
        for (const auto& k : hanabi::settings_keys::kKeys)
            if (k.resettable &&
                effective(current, k.path) != effective(defaults, k.path))
                changed_rows_.insert(k.row);
    }
    return changed_rows_.count(std::string(row)) != 0;
}

int Settings::row_override_count(std::string_view row) const {
    const auto* o = hanabi::settings_keys::overrides_for(row);
    if (o == nullptr) return 0;
    if (std::string_view(o->state) == "session_theme")
        return static_cast<int>(session_theme_.size());
    if (std::string_view(o->state) == "sound_override")
        return static_cast<int>(sound_override_.size());
    int n = 0;
    for (const auto& [id, r] : thread_settlement_)
        if (r.auto_opt_out) ++n;
    return n;
}

void Settings::clear_row_overrides(std::string_view row) {
    const auto* o = hanabi::settings_keys::overrides_for(row);
    if (o == nullptr) return;
    if (std::string_view(o->state) == "session_theme") {
        session_theme_.clear();
        return;
    }
    if (std::string_view(o->state) == "sound_override") {
        sound_override_.clear();
        return;
    }
    // Opt-outs only. A settled thread stays settled; the row governs
    // whether idle threads settle themselves, not what anybody filed.
    for (auto it = thread_settlement_.begin(); it != thread_settlement_.end();) {
        it->second.auto_opt_out = false;
        if (it->second.empty()) it = thread_settlement_.erase(it);
        else ++it;
    }
    ++settlement_revision_;
}

bool Settings::reset_row(std::string_view row) {
    const auto keys = hanabi::settings_keys::resettable_for(row);
    if (keys.empty()) return false;
    json current = serialize_settings(true);
    const Settings fresh;
    const json defaults = fresh.serialize_settings(false);
    for (const auto* k : keys) {
        if (const json* v = at_path(defaults, k->path)) set_path(current, k->path, *v);
        else erase_path(current, k->path);
    }
    apply_settings_json(current);
    clear_row_overrides(row);
    // The loader doesn't move the font revision, and a reset font has to
    // reach the transcript the way a chosen one does.
    ++font_revision_;
    mark_settings_dirty();
    request_save();
    return true;
}

bool Settings::apply_row_to_all_threads(std::string_view row) {
    if (row_override_count(row) == 0) return false;
    clear_row_overrides(row);
    request_save();
    return true;
}

bool Settings::export_to(const std::string& path) {
    if (!write_save_file_now(std::chrono::steady_clock::now())) return false;
    std::ifstream in(get_settings_path(), std::ios::binary);
    if (!in.good()) return false;
    const json current = json::parse(in, nullptr, false);
    if (current.is_discarded()) return false;
    const std::time_t now = std::time(nullptr);
    char stamp[32] = {};
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&now));
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.good()) return false;
    out << hanabi::settings_transfer::envelope(current, stamp).dump(2);
    return out.good();
}

Settings::ImportPreview Settings::import_preview(const std::string& path) {
    ImportPreview p;
    // The preview compares the import against the file, so a pending
    // burst has to be in that file first or the comparison is against
    // choices the reader already changed.
    if (save_pending_ && !write_save_file_now(std::chrono::steady_clock::now())) {
        p.error = "cannot write the settings file";
        return p;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        p.error = "cannot read " + path;
        return p;
    }
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto got = hanabi::settings_transfer::extract(bytes);
    if (got.verdict != hanabi::settings_transfer::Verdict::Ok) {
        p.error = std::string(hanabi::settings_transfer::reason(got.verdict));
        return p;
    }
    p.keys = got.keys;
    json current = json::object();
    if (std::ifstream cur(get_settings_path(), std::ios::binary); cur.good()) {
        current = json::parse(cur, nullptr, false);
        if (current.is_discarded()) current = json::object();
    }
    for (const auto& change : hanabi::settings_transfer::changes(current, got.settings)) {
        if (change.replace) ++p.replacing;
        p.changes.push_back(change.replace ? change.key + ": " + change.current +
                                                  " \xe2\x86\x92 " + change.incoming
                                            : change.key + ": adds " + change.incoming);
    }
    return p;
}

static std::string import_backup_path(const std::string& settings) {
    return settings + ".before-import";
}

bool Settings::has_import_undo() const {
    std::ifstream in(import_backup_path(get_settings_path()), std::ios::binary);
    return in.good();
}

std::string Settings::undo_import() {
    const std::string backup = import_backup_path(get_settings_path());
    std::ifstream in(backup, std::ios::binary);
    if (!in.good()) return "there is no import to undo";
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    if (json::parse(bytes, nullptr, false).is_discarded())
        return "the kept copy would not load";
    std::ofstream out(get_settings_path(), std::ios::binary | std::ios::trunc);
    if (!out.good()) return "cannot write the settings file";
    out << bytes;
    out.close();
    std::error_code ec;
    std::filesystem::remove(backup, ec);
    // Undo replaces the file on purpose, pending burst included: the
    // synchronous setters would have written those changes and this
    // copy would still have gone over them. Flushing here would put
    // the undone state straight back.
    save_pending_ = false;
    save_failed_ = false;
    if (!load_save_file_from_disk()) return "the settings file would not load";
    return "";
}

std::string Settings::import_from(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) return "cannot read " + path;
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto got = hanabi::settings_transfer::extract(bytes);
    if (got.verdict != hanabi::settings_transfer::Verdict::Ok)
        return std::string(hanabi::settings_transfer::reason(got.verdict));
    if (!write_save_file_now(std::chrono::steady_clock::now()))
        return "cannot write the settings file";
    json current = json::object();
    {
        std::ifstream cur(get_settings_path(), std::ios::binary);
        if (cur.good()) {
            current = json::parse(cur, nullptr, false);
            if (current.is_discarded()) current = json::object();
        }
    }
    // Keep what is about to be replaced, and refuse the import when that
    // copy cannot be written: an apply with no way back is the failure the
    // preview exists to prevent.
    {
        std::ofstream keep(import_backup_path(get_settings_path()),
                           std::ios::binary | std::ios::trunc);
        if (!keep.good()) return "cannot keep a copy of the current settings";
        keep << current.dump(2);
        if (!keep.good()) return "cannot keep a copy of the current settings";
    }
    const json merged = hanabi::settings_transfer::merge(current, got.settings);
    std::ofstream out(get_settings_path(), std::ios::binary | std::ios::trunc);
    if (!out.good()) return "cannot write the settings file";
    out << merged.dump(2);
    out.close();
    if (!load_save_file_from_disk()) return "the settings file would not load";
    mark_settings_dirty();
    return "";
}

// The ratio is clamped on READ as well as on write. A settings.json that was
// hand-edited, half-written by a crash, or produced by a future build with
// different limits must not be able to give this window a pane of zero width;
// the clamp is the one place that cannot be skipped.
bool Settings::get_split_open() const { return split_open_; }
float Settings::get_split_ratio() const { return split_ratio_; }
int Settings::get_split_focused_pane() const { return split_focused_pane_; }
const std::string& Settings::get_split_pane(int index) const {
    static const std::string kEmpty;
    if (index < 0 || index > 1) return kEmpty;
    return split_panes_[index];
}
void Settings::set_split(bool open, float ratio, const std::string& left,
                         const std::string& right, int focusedPane) {
    const float clamped = hanabi::clamp_split_ratio(ratio);
    const int focused = std::clamp(focusedPane, 0, 1);
    if (split_open_ == open && split_ratio_ == clamped &&
        split_panes_[0] == left && split_panes_[1] == right &&
        split_focused_pane_ == focused)
        return;  // no churn: this is written from a drag, sixty times a second
    split_open_ = open;
    split_ratio_ = clamped;
    split_panes_[0] = left;
    split_panes_[1] = right;
    split_focused_pane_ = focused;
    request_save();
}

int Settings::get_window_width() const { return window_width_; }
int Settings::get_window_height() const { return window_height_; }
void Settings::set_window_geometry(int w, int h) {
    window_width_ = w;
    window_height_ = h;
}
const std::string& Settings::get_last_session() const { return last_session_; }
void Settings::set_last_session(const std::string& id) { last_session_ = id; }

const std::vector<std::string>& Settings::get_open_tabs() const {
    return open_tabs_;
}
const std::string& Settings::get_active_tab() const { return active_tab_; }
const std::string& Settings::get_tab_layout() const { return tab_layout_; }
bool Settings::get_station_layout() const { return station_layout_; }
void Settings::set_station_layout(bool on) {
    if (on == station_layout_) return;
    station_layout_ = on;
    request_save();
}
const std::string& Settings::get_workspaces_json() const { return workspaces_json_; }
void Settings::set_workspaces_json(std::string json) { workspaces_json_ = std::move(json); }
void Settings::set_tab_layout(std::string layoutJson) {
    tab_layout_ = std::move(layoutJson);
}
const std::vector<std::string>& Settings::get_pinned_tabs() const {
    return pinned_tabs_;
}
void Settings::set_open_tabs(std::vector<std::string> ids, std::string activeId,
                             std::vector<std::string> pinnedIds) {
    open_tabs_ = std::move(ids);
    active_tab_ = std::move(activeId);
    pinned_tabs_ = std::move(pinnedIds);
}

const std::string& Settings::get_theme() const { return theme_; }
void Settings::set_theme(const std::string& mode) {
    theme_ = mode;
    // Ask for the save here so a theme change survives relaunch without
    // callers having to remember to write_save_file() themselves.
    request_save();
}

const std::string& Settings::get_font_choice() const { return font_choice_; }
void Settings::set_font_choice(const std::string& font) {
    const std::string normalized = hanabi::normalize_font_choice(font);
    if (normalized == font_choice_) return;
    font_choice_ = normalized;
    ++font_revision_;
    request_save();
}
const std::string& Settings::get_font_weight() const { return font_weight_; }
void Settings::set_font_weight(const std::string& weight) {
    const std::string normalized = hanabi::normalize_font_weight(weight);
    if (normalized == font_weight_) return;
    font_weight_ = normalized;
    ++font_revision_;
    request_save();
}

const std::string& Settings::get_accent_choice() const {
    return accent_choice_;
}
void Settings::set_accent_choice(const std::string& key) {
    if (key == accent_choice_) return;
    accent_choice_ = key;
    request_save();
}

const std::string& Settings::get_background() const { return background_; }
void Settings::set_background(const std::string& key) {
    if (key == background_) return;
    background_ = key;
    request_save();
}
const std::string& Settings::get_background_dim() const { return background_dim_; }
void Settings::set_background_dim(const std::string& key) {
    if (key == background_dim_) return;
    background_dim_ = key;
    request_save();
}
const std::string& Settings::get_background_color() const { return background_color_; }
void Settings::set_background_color(const std::string& key) {
    if (key == background_color_) return;
    background_color_ = key;
    request_save();
}
const std::string& Settings::get_background_photo() const { return background_photo_; }
void Settings::set_background_photo(const std::string& path) {
    if (path == background_photo_) return;
    background_photo_ = path;
    request_save();
}

const std::string& Settings::get_highlight_choice() const {
    return highlight_choice_;
}
void Settings::set_highlight_choice(const std::string& key) {
    if (key == highlight_choice_) return;
    highlight_choice_ = key;
    request_save();
}

const std::string& Settings::get_settings_pane() const {
    return settings_pane_;
}
void Settings::set_settings_pane(const std::string& slug) {
    if (slug == settings_pane_) return;
    settings_pane_ = slug;
    request_save();
}

const std::string& Settings::get_backend_endpoint() const {
    return backend_endpoint_;
}
void Settings::set_backend_endpoint(const std::string& id) {
    if (id == backend_endpoint_) return;
    backend_endpoint_ = id;
    request_save();
}

const std::string& Settings::get_web_panel() const { return web_panel_; }
void Settings::set_web_panel(const std::string& id) {
    if (id == web_panel_) return;
    web_panel_ = id;
    request_save();
}

bool Settings::get_restore_tabs() const { return restore_tabs_; }
bool Settings::get_seen_welcome() const { return seen_welcome_; }
void Settings::set_seen_welcome(bool seen) {
    if (seen == seen_welcome_) return;
    seen_welcome_ = seen;
    request_save();
}
void Settings::set_restore_tabs(bool on) {
    if (on == restore_tabs_) return;
    restore_tabs_ = on;
    request_save();
}

bool Settings::get_preview_tabs() const { return preview_tabs_; }
void Settings::set_preview_tabs(bool on) {
    if (on == preview_tabs_) return;
    preview_tabs_ = on;
    request_save();
}

bool Settings::get_confirm_quit() const { return confirm_quit_; }
void Settings::set_confirm_quit(bool on) {
    // "Don't ask again" in the sheet lands here: that's the direct
    // mode now, and saying so keeps the mode and the switch in step.
    set_quit_mode(on ? hanabi::quit_confirmation::Mode::Ask
                     : hanabi::quit_confirmation::Mode::Direct);
}

hanabi::quit_confirmation::Mode Settings::get_quit_mode() const {
    return hanabi::quit_confirmation::mode_from(quit_mode_, confirm_quit_);
}

void Settings::set_quit_mode(hanabi::quit_confirmation::Mode mode) {
    const std::string name(hanabi::quit_confirmation::mode_name(mode));
    const bool confirm = mode == hanabi::quit_confirmation::Mode::Ask;
    if (name == quit_mode_ && confirm == confirm_quit_) return;
    quit_mode_ = name;
    confirm_quit_ = confirm;
    request_save();
}

bool Settings::get_diff_cards() const { return diff_cards_; }
void Settings::set_diff_cards(bool on) {
    if (on == diff_cards_) return;
    diff_cards_ = on;
    request_save();
}
const std::string& Settings::get_diff_layout() const { return diff_layout_; }
void Settings::set_diff_layout(const std::string& layout) {
    if ((layout != "stacked" && layout != "split") || layout == diff_layout_) return;
    diff_layout_ = layout;
    request_save();
}
const std::string& Settings::get_diff_colors() const { return diff_colors_; }
void Settings::set_diff_colors(const std::string& colors) {
    if ((colors != "red_green" && colors != "blue_orange") || colors == diff_colors_)
        return;
    diff_colors_ = colors;
    request_save();
}
bool Settings::get_diff_hide_whitespace() const { return diff_hide_whitespace_; }
void Settings::set_diff_hide_whitespace(bool on) {
    if (on == diff_hide_whitespace_) return;
    diff_hide_whitespace_ = on;
    request_save();
}
bool Settings::get_changed_file_rows() const { return changed_file_rows_; }
void Settings::set_changed_file_rows(bool on) {
    if (on == changed_file_rows_) return;
    changed_file_rows_ = on;
    request_save();
}
const std::string& Settings::get_apply_mode() const { return apply_mode_; }
void Settings::set_apply_mode(const std::string& mode) {
    if (mode != "after_tool_round" && mode != "end_of_turn" && mode != "interrupt") return;
    if (mode == apply_mode_) return;
    apply_mode_ = mode;
    request_save();
}
bool Settings::get_send_chords() const { return send_chords_; }
void Settings::set_send_chords(bool on) {
    if (on == send_chords_ && experiments_.count("sendChords") != 0) return;
    send_chords_ = on;
    experiments_["sendChords"] = on;
    request_save();
}
std::optional<bool> Settings::experiment_choice(const std::string& key) const {
    const auto at = experiments_.find(key);
    if (at != experiments_.end()) return at->second;
    if (key == "sendChords") return send_chords_ ? std::optional<bool>(true) : std::nullopt;
    return std::nullopt;
}
void Settings::set_experiment_choice(const std::string& key, bool on) {
    if (key == "sendChords") {
        set_send_chords(on);
        return;
    }
    const auto at = experiments_.find(key);
    if (at != experiments_.end() && at->second == on) return;
    experiments_[key] = on;
    request_save();
}
bool Settings::get_node_picker_kinds() const {
    const auto* c = hanabi::experiments::find("nodePickerKinds");
    return c != nullptr &&
           hanabi::experiments::effective(*c, experiment_choice(c->key));
}
void Settings::set_node_picker_kinds(bool on) {
    set_experiment_choice("nodePickerKinds", on);
}
bool Settings::get_element_table_tools() const {
    const auto* c = hanabi::experiments::find("elementTableTools");
    return c != nullptr &&
           hanabi::experiments::effective(*c, experiment_choice(c->key));
}
void Settings::set_element_table_tools(bool on) {
    set_experiment_choice("elementTableTools", on);
}
bool Settings::get_pinch_pane_zoom() const {
    const auto* c = hanabi::experiments::find("pinchPaneZoom");
    return c != nullptr &&
           hanabi::experiments::effective(*c, experiment_choice(c->key));
}
void Settings::set_pinch_pane_zoom(bool on) {
    set_experiment_choice("pinchPaneZoom", on);
}
bool Settings::get_double_click_tab_handle_zoom() const {
    return double_click_tab_handle_zoom_;
}
void Settings::set_double_click_tab_handle_zoom(bool on) {
    if (on == double_click_tab_handle_zoom_) return;
    double_click_tab_handle_zoom_ = on;
    request_save();
}
const std::string& Settings::get_pane_zoom_path() const { return pane_zoom_path_; }
void Settings::set_pane_zoom_path(const std::string& path) {
    if (path == pane_zoom_path_) return;
    pane_zoom_path_ = path;
    request_save();
}
bool Settings::get_inbox_triage() const {
    for (const auto& d : hanabi::triage::kDefinitions)
        if (get_triage_enabled(std::string(d.key))) return true;
    return false;
}
void Settings::set_inbox_triage(bool on) {
    inbox_triage_ = on;
    for (const auto& d : hanabi::triage::kDefinitions)
        if (hanabi::triage::legacy(d.command)) triage_enabled_[std::string(d.key)] = on;
    request_save();
}
bool Settings::get_triage_enabled(const std::string& key) const {
    if (const auto at = triage_enabled_.find(key); at != triage_enabled_.end())
        return at->second;
    // No per-command choice yet. An install that had the old master on keeps
    // the commands that master covered; everything else ships off, one by
    // one, because a plain letter doing something nobody asked for is why
    // they ship off at all.
    const auto* d = hanabi::triage::find(key);
    return d != nullptr && inbox_triage_ && hanabi::triage::legacy(d->command);
}
void Settings::set_triage_enabled(const std::string& key, bool on) {
    if (hanabi::triage::find(key) == nullptr) return;
    if (get_triage_enabled(key) == on && triage_enabled_.count(key)) return;
    triage_enabled_[key] = on;
    request_save();
}
std::string Settings::get_triage_binding(const std::string& key) const {
    auto it = triage_bindings_.find(key);
    if (it != triage_bindings_.end()) return it->second;
    if (const auto* d = hanabi::triage::find(key)) return std::string(d->shipped);
    return {};
}
void Settings::set_triage_binding(const std::string& key, const std::string& binding) {
    const auto* d = hanabi::triage::find(key);
    if (d == nullptr) return;
    const std::string normalized =
        hanabi::triage::serialize_binding(hanabi::triage::parse_binding(binding));
    if (normalized == std::string(d->shipped)) {
        if (triage_bindings_.erase(key) == 0) return;
    } else {
        auto it = triage_bindings_.find(key);
        if (it != triage_bindings_.end() && it->second == normalized) return;
        triage_bindings_[key] = normalized;
    }
    request_save();
}
bool Settings::get_escape_stops() const { return escape_stops_; }
void Settings::set_escape_stops(bool on) {
    if (on == escape_stops_) return;
    escape_stops_ = on;
    request_save();
}

double Settings::get_text_scale() const { return text_scale_; }
void Settings::set_text_scale(double scale) {
    const double next = hanabi::text_zoom::sanitize(scale);
    if (next == text_scale_) return;
    text_scale_ = next;
    request_save();
}

double Settings::get_side_text_scale(bool user) const {
    return user ? user_text_scale_ : assistant_text_scale_;
}
void Settings::set_side_text_scale(bool user, double scale) {
    const double next = hanabi::text_zoom::sanitize(scale);
    double& slot = user ? user_text_scale_ : assistant_text_scale_;
    if (next == slot) return;
    slot = next;
    request_save();
}

int Settings::get_side_text_points(bool user) const {
    return hanabi::fonts::side_points_from_scale(get_side_text_scale(user));
}
void Settings::set_side_text_points(bool user, int points) {
    set_side_text_scale(user, hanabi::fonts::side_scale_from_points(points));
}

int Settings::get_line_spacing() const { return line_spacing_; }
void Settings::set_line_spacing(int percent) {
    const int next = hanabi::line_spacing::clamp(percent);
    if (next == line_spacing_) return;
    line_spacing_ = next;
    request_save();
}

bool Settings::get_pane_focus_ring() const { return pane_focus_ring_; }
void Settings::set_pane_focus_ring(bool on) {
    if (on == pane_focus_ring_) return;
    pane_focus_ring_ = on;
    request_save();
}

int Settings::get_pane_ring_strength() const { return pane_ring_strength_; }
void Settings::set_pane_ring_strength(int percent) {
    const int next = hanabi::clamp_pane_ring_strength_percent(percent);
    if (next == pane_ring_strength_) return;
    pane_ring_strength_ = next;
    request_save();
}

bool Settings::get_load_earlier_automatically() const {
    return load_earlier_automatically_;
}
void Settings::set_load_earlier_automatically(bool on) {
    if (on == load_earlier_automatically_) return;
    load_earlier_automatically_ = on;
    request_save();
}

bool Settings::get_pin_prompt_at_top() const { return pin_prompt_at_top_; }
void Settings::set_pin_prompt_at_top(bool on) {
    if (on == pin_prompt_at_top_) return;
    pin_prompt_at_top_ = on;
    if (auto_save_enabled) write_save_file();
}

bool Settings::get_broadcast_mode() const { return broadcast_mode_; }
void Settings::set_broadcast_mode(bool on) {
    if (on == broadcast_mode_) return;
    broadcast_mode_ = on;
    hanabi::redact::set_broadcast_mode(on);
    request_save();
}

bool Settings::get_jump_to_latest() const { return jump_to_latest_; }
void Settings::set_jump_to_latest(bool on) {
    if (on == jump_to_latest_) return;
    jump_to_latest_ = on;
    request_save();
}

bool Settings::get_show_minimap() const { return show_minimap_; }
void Settings::set_show_minimap(bool on) {
    if (on == show_minimap_) return;
    show_minimap_ = on;
    request_save();
}

bool Settings::get_run_chime() const { return run_chime_; }
void Settings::set_run_chime(bool on) {
    if (on == run_chime_) return;
    run_chime_ = on;
    forget_quiet_snapshot();
    request_save();
}

bool Settings::get_notify_finished() const { return notify_finished_; }
void Settings::set_notify_finished(bool on) {
    if (on == notify_finished_) return;
    notify_finished_ = on;
    forget_quiet_snapshot();
    request_save();
}
bool Settings::get_notify_blocked() const { return notify_blocked_; }
void Settings::set_notify_blocked(bool on) {
    if (on == notify_blocked_) return;
    notify_blocked_ = on;
    forget_quiet_snapshot();
    request_save();
}
bool Settings::get_notify_waiting() const { return notify_waiting_; }
void Settings::set_notify_waiting(bool on) {
    if (on == notify_waiting_) return;
    notify_waiting_ = on;
    forget_quiet_snapshot();
    request_save();
}
bool Settings::get_notify_updates() const { return notify_updates_; }
void Settings::set_notify_updates(bool on) {
    if (on == notify_updates_) return;
    notify_updates_ = on;
    forget_quiet_snapshot();
    request_save();
}
bool Settings::get_notify_subagents() const { return notify_subagents_; }
void Settings::set_notify_subagents(bool on) {
    if (on == notify_subagents_) return;
    notify_subagents_ = on;
    request_save();
}

hanabi::notification_prefs::Prefs Settings::notification_prefs() const {
    return {notifications_enabled_, notify_blocked_, notify_waiting_,
            notify_finished_, notify_updates_, run_chime_, spoken_alerts_};
}
void Settings::store_notification_prefs(const hanabi::notification_prefs::Prefs& p) {
    notifications_enabled_ = p.show;
    notify_blocked_ = p.blocked;
    notify_waiting_ = p.waiting;
    notify_finished_ = p.finished;
    notify_updates_ = p.updates;
    run_chime_ = p.chime;
    spoken_alerts_ = p.spoken;
}
bool Settings::notifications_are_quiet() const {
    return notification_prefs() == hanabi::notification_prefs::quiet();
}
bool Settings::can_undo_quiet() const {
    return before_quiet_.has_value() && notifications_are_quiet();
}
void Settings::apply_quiet_notifications() {
    hanabi::notification_prefs::Preset p{notification_prefs(), before_quiet_};
    p.apply_quiet();
    if (p.prefs == notification_prefs() && p.before_quiet == before_quiet_) return;
    store_notification_prefs(p.prefs);
    before_quiet_ = p.before_quiet;
    request_save();
}
bool Settings::undo_quiet_notifications() {
    hanabi::notification_prefs::Preset p{notification_prefs(), before_quiet_};
    if (!p.undo_quiet()) return false;
    store_notification_prefs(p.prefs);
    before_quiet_ = p.before_quiet;
    request_save();
    return true;
}
void Settings::apply_default_notifications() {
    hanabi::notification_prefs::Preset p{notification_prefs(), before_quiet_};
    p.apply_defaults(kinds_on_by_default_);
    store_notification_prefs(p.prefs);
    before_quiet_.reset();
    notify_subagents_ = true;
    notification_sound_ = true;
    request_save();
}
bool Settings::get_spoken_alerts() const { return spoken_alerts_; }
void Settings::set_spoken_alerts(bool on) {
    if (on == spoken_alerts_) return;
    spoken_alerts_ = on;
    forget_quiet_snapshot();
    request_save();
}
bool Settings::get_spoken_blocked() const { return spoken_blocked_; }
void Settings::set_spoken_blocked(bool on) {
    if (on == spoken_blocked_) return;
    spoken_blocked_ = on;
    request_save();
}
bool Settings::get_spoken_waiting() const { return spoken_waiting_; }
void Settings::set_spoken_waiting(bool on) {
    if (on == spoken_waiting_) return;
    spoken_waiting_ = on;
    request_save();
}
bool Settings::get_spoken_finished() const { return spoken_finished_; }
void Settings::set_spoken_finished(bool on) {
    if (on == spoken_finished_) return;
    spoken_finished_ = on;
    request_save();
}
bool Settings::get_run_music() const { return run_music_; }
void Settings::set_run_music(bool on) {
    if (on == run_music_) return;
    run_music_ = on;
    request_save();
}
bool Settings::get_dock_badge() const { return dock_badge_; }
void Settings::set_dock_badge(bool on) {
    if (on == dock_badge_) return;
    dock_badge_ = on;
    request_save();
}
bool Settings::get_menu_bar_counts() const { return menu_bar_counts_; }
void Settings::set_menu_bar_counts(bool on) {
    if (on == menu_bar_counts_) return;
    menu_bar_counts_ = on;
    request_save();
}
bool Settings::finish_watch(const std::string& id) const {
    return finish_watches_.count(id) != 0;
}
void Settings::set_finish_watch(const std::string& id, bool on) {
    if (id.empty() || finish_watch(id) == on) return;
    if (on) finish_watches_.insert(id);
    else finish_watches_.erase(id);
    request_save();
}
std::set<std::string> Settings::finish_watches() const { return finish_watches_; }

bool Settings::get_spotlight_indexing() const { return spotlight_indexing_; }
void Settings::set_spotlight_indexing(bool on) {
    if (on == spotlight_indexing_) return;
    spotlight_indexing_ = on;
    request_save();
}

bool Settings::get_send_usage_data() const { return send_usage_data_; }
void Settings::set_send_usage_data(bool on) {
    if (on == send_usage_data_) return;
    send_usage_data_ = on;
    request_save();
}

const std::string& Settings::get_user_font() const { return user_font_; }
void Settings::set_user_font(const std::string& key) {
    if (key == user_font_) return;
    user_font_ = key;
    ++font_revision_;
    request_save();
}

const std::string& Settings::get_assistant_font() const {
    return assistant_font_;
}
void Settings::set_assistant_font(const std::string& key) {
    if (key == assistant_font_) return;
    assistant_font_ = key;
    ++font_revision_;
    request_save();
}

const std::string& Settings::get_side_font_weight(bool user) const {
    return user ? user_font_weight_ : assistant_font_weight_;
}
void Settings::set_side_font_weight(bool user, const std::string& weight) {
    std::string& slot = user ? user_font_weight_ : assistant_font_weight_;
    const std::string normalized = hanabi::normalize_side_font_weight(weight);
    if (normalized == slot) return;
    slot = normalized;
    ++font_revision_;
    request_save();
}

const std::string& Settings::get_code_font() const { return code_font_; }
void Settings::set_code_font(const std::string& key) {
    const std::string normalized = hanabi::normalize_code_font(key);
    if (normalized == code_font_) return;
    code_font_ = normalized;
    ++font_revision_;
    request_save();
}
int Settings::get_code_font_size() const { return code_font_size_; }
void Settings::set_code_font_size(int points) {
    const int next = points <= 0 ? 0 : hanabi::fonts::resolve_code_points(points);
    if (next == code_font_size_) return;
    code_font_size_ = next;
    ++font_revision_;
    request_save();
}

const std::string& Settings::get_minimap_hidden_marks() const {
    return minimap_hidden_marks_;
}
void Settings::set_minimap_hidden_marks(const std::string& keys) {
    if (keys == minimap_hidden_marks_) return;
    minimap_hidden_marks_ = keys;
    request_save();
}

bool Settings::get_notifications_enabled() const {
    return notifications_enabled_;
}
void Settings::set_notifications_enabled(bool on) {
    if (on == notifications_enabled_) return;
    notifications_enabled_ = on;
    forget_quiet_snapshot();
    request_save();
}

const std::string& Settings::get_export_dir() const { return export_dir_; }
void Settings::set_export_dir(const std::string& dir) {
    if (dir == export_dir_) return;  // no change — skip the write
    export_dir_ = dir;
    request_save();
}

bool Settings::get_sidebar_collapsed() const { return sidebar_collapsed_; }
void Settings::set_sidebar_collapsed(bool collapsed) {
    if (sidebar_collapsed_ == collapsed) return;  // no-op, no needless write
    sidebar_collapsed_ = collapsed;
    request_save();
}

std::uint64_t Settings::get_cache_cap_bytes() const { return cache_cap_bytes_; }
void Settings::set_cache_cap_bytes(std::uint64_t bytes) {
    if (bytes == cache_cap_bytes_) return;  // no change — skip the write
    cache_cap_bytes_ = bytes;
    // Ask for the save (mirrors set_theme) so the cap survives relaunch.
    request_save();
}

int Settings::get_transcript_cache_threads() const {
    return transcript_cache_threads_;
}
void Settings::set_transcript_cache_threads(int threads) {
    const int clamped = hanabi::transcript_cache_limits::clamp_threads(threads);
    if (clamped == transcript_cache_threads_) return;
    transcript_cache_threads_ = clamped;
    request_save();
}

int Settings::get_transcript_cache_messages() const {
    return transcript_cache_messages_;
}
void Settings::set_transcript_cache_messages(int messages) {
    const int clamped = hanabi::transcript_cache_limits::clamp_messages(messages);
    if (clamped == transcript_cache_messages_) return;
    transcript_cache_messages_ = clamped;
    request_save();
}

std::uint64_t Settings::get_message_index_bytes() const {
    return message_index_bytes_;
}
void Settings::set_message_index_bytes(std::uint64_t bytes) {
    const std::uint64_t choice = hanabi::message_index_limits::normalize(bytes);
    if (choice == message_index_bytes_) return;
    message_index_bytes_ = choice;
    request_save();
}

const std::vector<std::string>& Settings::get_starred() const {
    return starred_ids_;
}
bool Settings::is_starred(const std::string& id) const {
    return starred_set_.count(id) != 0;
}
void Settings::set_starred(const std::string& id, bool starred) {
    auto it = std::find(starred_ids_.begin(), starred_ids_.end(), id);
    const bool present = (it != starred_ids_.end());
    if (starred && !present) {
        starred_ids_.push_back(id);
        starred_set_.insert(id);
    } else if (!starred && present) {
        starred_ids_.erase(it);
        starred_set_.erase(id);
    } else {
        return;  // no change — skip the write
    }
    // Ask for the save (mirrors set_theme) so a star survives relaunch.
    request_save();
}

std::optional<bool> Settings::get_archived(const std::string& id) const {
    auto it = archived_.find(id);
    if (it == archived_.end()) return std::nullopt;
    return it->second;
}
void Settings::set_archived(const std::string& id, bool archived) {
    auto it = archived_.find(id);
    if (it != archived_.end() && it->second == archived) return;
    archived_[id] = archived;
    request_save();
}

void Settings::clear_archived(const std::string& id) {
    if (archived_.erase(id) == 0) return;
    request_save();
}

bool Settings::is_muted(const std::string& id) const {
    return muted_set_.count(id) != 0;
}
void Settings::set_muted(const std::string& id, bool muted) {
    auto it = std::find(muted_ids_.begin(), muted_ids_.end(), id);
    const bool present = (it != muted_ids_.end());
    if (muted && !present) {
        muted_ids_.push_back(id);
        muted_set_.insert(id);
    } else if (!muted && present) {
        muted_ids_.erase(it);
        muted_set_.erase(id);
    } else {
        return;  // no change — skip the write
    }
    request_save();
}

const std::map<std::string, hanabi::settlement::Record>&
Settings::get_thread_settlement() const {
    return thread_settlement_;
}
hanabi::settlement::Record Settings::settlement_record(
    const std::string& id) const {
    const auto it = thread_settlement_.find(id);
    return it == thread_settlement_.end() ? hanabi::settlement::Record{}
                                          : it->second;
}
void Settings::set_settlement_record(const std::string& id,
                                     hanabi::settlement::Record record) {
    if (id.empty()) return;
    if (record.empty()) {
        if (thread_settlement_.erase(id) == 0) return;
    } else {
        const auto it = thread_settlement_.find(id);
        if (it != thread_settlement_.end() && it->second == record) return;
        thread_settlement_[id] = record;
    }
    ++settlement_revision_;
    request_save();
}
bool Settings::get_auto_settle_idle() const { return auto_settle_idle_; }
void Settings::set_auto_settle_idle(bool on) {
    if (on == auto_settle_idle_) return;
    auto_settle_idle_ = on;
    ++settlement_revision_;
    request_save();
}
int Settings::get_auto_settle_days() const { return auto_settle_days_; }
void Settings::set_auto_settle_days(int days) {
    days = hanabi::settlement::clamped_days(days);
    if (days == auto_settle_days_) return;
    auto_settle_days_ = days;
    ++settlement_revision_;
    request_save();
}

const hanabi::settlement::Inputs& Settings::settlement_inputs(
    std::int64_t now) const {
    if (settlement_cache_revision_ != settlement_revision_ ||
        settlement_cache_.now != now) {
        settlement_cache_ = {};
        settlement_cache_.rules.idle = auto_settle_idle_;
        settlement_cache_.rules.idle_days = auto_settle_days_;
        settlement_cache_.records = thread_settlement_;
        settlement_cache_.now = now;
        settlement_cache_revision_ = settlement_revision_;
    }
    return settlement_cache_;
}

const std::vector<std::string>& Settings::get_row_order(
    const std::string& folder) const {
    static const std::vector<std::string> kNone;
    auto it = row_order_.find(folder);
    return it == row_order_.end() ? kNone : it->second;
}
const std::map<std::string, std::vector<std::string>>&
Settings::get_all_row_order() const {
    return row_order_;
}
void Settings::set_row_order(const std::string& folder,
                             std::vector<std::string> ids) {
    if (ids.empty()) {
        // An empty order is the absence of one, not an empty list: keeping the
        // key would leave "this folder is hand-arranged" true forever.
        if (row_order_.erase(folder) == 0) return;
    } else {
        auto it = row_order_.find(folder);
        if (it != row_order_.end() && it->second == ids) return;
        row_order_[folder] = std::move(ids);
    }
    request_save();
}

const std::string& Settings::get_selected_view() const { return selected_view_; }
void Settings::set_selected_view(const std::string& id) {
    if (id == selected_view_) return;
    selected_view_ = id;
    request_save();
}

const std::vector<std::string>& Settings::get_expanded_parents() const {
    return expanded_parents_;
}
void Settings::set_expanded_parents(std::vector<std::string> ids) {
    if (ids == expanded_parents_) return;
    expanded_parents_ = std::move(ids);
    request_save();
}

const std::string& Settings::get_sidebar_panel() const { return sidebar_panel_; }
void Settings::set_sidebar_panel(const std::string& id) {
    if (id == sidebar_panel_) return;
    sidebar_panel_ = id;
    request_save();
}
const std::vector<std::string>& Settings::get_collapsed_sections() const {
    return collapsed_sections_;
}
void Settings::set_collapsed_sections(std::vector<std::string> keys) {
    if (keys == collapsed_sections_) return;
    collapsed_sections_ = std::move(keys);
    request_save();
}
bool Settings::get_show_hidden_sessions() const { return show_hidden_sessions_; }
void Settings::set_show_hidden_sessions(bool on) {
    if (on == show_hidden_sessions_) return;
    show_hidden_sessions_ = on;
    request_save();
}
const std::string& Settings::get_hide_sessions_matching() const {
    return hide_sessions_matching_;
}
void Settings::set_hide_sessions_matching(const std::string& pattern) {
    if (pattern == hide_sessions_matching_) return;
    hide_sessions_matching_ = pattern;
    request_save();
}
bool Settings::get_needs_you_first() const { return needs_you_first_; }
void Settings::set_needs_you_first(bool on) {
    if (on == needs_you_first_) return;
    needs_you_first_ = on;
    request_save();
}

bool Settings::get_search_content() const { return search_content_; }
void Settings::set_search_content(bool on) {
    if (on == search_content_) return;
    search_content_ = on;
    request_save();
}
bool Settings::get_search_include_subagents() const { return search_include_subagents_; }
void Settings::set_search_include_subagents(bool on) {
    if (on == search_include_subagents_) return;
    search_include_subagents_ = on;
    request_save();
}
bool Settings::get_search_include_settings() const { return search_include_settings_; }
void Settings::set_search_include_settings(bool on) {
    if (on == search_include_settings_) return;
    search_include_settings_ = on;
    request_save();
}
bool Settings::get_search_include_archived() const { return search_include_archived_; }
void Settings::set_search_include_archived(bool on) {
    if (on == search_include_archived_) return;
    search_include_archived_ = on;
    request_save();
}
bool Settings::get_search_panel_live() const { return search_panel_live_; }
void Settings::set_search_panel_live(bool on) {
    if (on == search_panel_live_) return;
    search_panel_live_ = on;
    request_save();
}

const hanabi::views::Store& Settings::saved_views() const { return saved_views_; }
hanabi::views::Store& Settings::saved_views_mut() { return saved_views_; }
void Settings::save_views() {
    request_save();
}

bool Settings::is_blocked_acknowledged(const std::string& localId) const {
    return hanabi::model::acknowledged(acknowledged_blocked_, localId);
}

void Settings::set_blocked_acknowledged(const std::string& localId) {
    if (hanabi::model::acknowledge(acknowledged_blocked_, localId))
        request_save();
}

const std::vector<std::string>& Settings::get_collapsed_shelves() const {
    return collapsed_shelves_;
}
bool Settings::is_shelf_collapsed(const std::string& key) const {
    for (const auto& s : collapsed_shelves_)
        if (s == key) return true;
    return false;
}
void Settings::set_shelf_collapsed(const std::string& key, bool collapsed) {
    auto it =
        std::find(collapsed_shelves_.begin(), collapsed_shelves_.end(), key);
    const bool present = (it != collapsed_shelves_.end());
    if (collapsed && !present) {
        collapsed_shelves_.push_back(key);
    } else if (!collapsed && present) {
        collapsed_shelves_.erase(it);
    } else {
        return;
    }
    request_save();
}

int64_t Settings::get_last_read(std::string_view id) const {
    auto it = last_read_.find(id);
    return it == last_read_.end() ? 0 : it->second;
}
int64_t Settings::get_read_seq(std::string_view id) const {
    auto it = read_seq_.find(id);
    return it == read_seq_.end() ? 0 : it->second;
}
void Settings::set_read_seq(const std::string& id, int64_t seq) {
    if (id.empty() || seq <= 0) return;
    auto it = read_seq_.find(id);
    if (it != read_seq_.end() && it->second >= seq) return;
    read_seq_[id] = seq;
    ++read_revision_;
    request_save();
}
std::uint64_t Settings::read_revision() const { return read_revision_; }
void Settings::set_last_read(const std::string& id, int64_t stamp) {
    if (id.empty() || stamp <= 0) return;
    auto it = last_read_.find(id);
    if (it != last_read_.end() && it->second == stamp) return;  // no churn
    last_read_[id] = stamp;
    prune_last_read();
    request_save();
}

std::size_t Settings::last_read_count() const { return last_read_.size(); }

void Settings::prune_last_read() {
    if (last_read_.size() <= kMaxLastRead) return;
    // By STAMP, not by insertion order: the stamp is the moment the thread was
    // last read, so "oldest" means what it should mean. nth_element rather
    // than a sort because a load can arrive thousands over the cap at once and
    // the ranking of the survivors is not wanted, only the cut.
    std::vector<std::pair<int64_t, const std::string*>> byStamp;
    byStamp.reserve(last_read_.size());
    for (const auto& kv : last_read_)
        byStamp.emplace_back(kv.second, &kv.first);
    const std::size_t drop = last_read_.size() - kMaxLastRead;
    std::nth_element(byStamp.begin(), byStamp.begin() + static_cast<long>(drop),
                     byStamp.end(), [](const auto& a, const auto& b) {
                         return a.first < b.first;
                     });
    // Copy the ids out before erasing: the pointers are into the map's own
    // keys and erasing invalidates the one being erased.
    std::vector<std::string> doomed;
    doomed.reserve(drop);
    for (std::size_t i = 0; i < drop; ++i) doomed.push_back(*byStamp[i].second);
    for (const std::string& id : doomed) {
        last_read_.erase(id);
        read_seq_.erase(id);
    }
}

int Settings::get_tool_fold(const std::string& id) const {
    auto it = tool_fold_.find(id);
    return it == tool_fold_.end() ? 0 : it->second;
}
bool Settings::is_turn_starred(const std::string& session_id, const std::string& message_id) const {
    auto it = starred_turns_.find(session_id);
    if (it == starred_turns_.end()) return false;
    return std::find(it->second.begin(), it->second.end(), message_id) != it->second.end();
}
const std::vector<std::string>& Settings::starred_turns(const std::string& session_id) const {
    static const std::vector<std::string> kNone;
    auto it = starred_turns_.find(session_id);
    return it == starred_turns_.end() ? kNone : it->second;
}
void Settings::set_turn_starred(const std::string& session_id, const std::string& message_id, bool on) {
    if (session_id.empty() || message_id.empty()) return;
    auto& ids = starred_turns_[session_id];
    auto found = std::find(ids.begin(), ids.end(), message_id);
    if (on == (found != ids.end())) {
        if (ids.empty()) starred_turns_.erase(session_id);
        return;
    }
    if (on) ids.push_back(message_id);
    else ids.erase(found);
    if (ids.empty()) starred_turns_.erase(session_id);
    request_save();
}
const std::string& Settings::get_session_theme(const std::string& id) const {
    static const std::string kNone;
    auto it = session_theme_.find(id);
    return it == session_theme_.end() ? kNone : it->second;
}
void Settings::set_session_theme(const std::string& id, const std::string& choice) {
    if (id.empty()) return;
    if (choice.empty()) {
        if (session_theme_.erase(id) == 0) return;
    } else {
        auto it = session_theme_.find(id);
        if (it != session_theme_.end() && it->second == choice) return;
        session_theme_[id] = choice;
    }
    request_save();
}
bool Settings::get_thread_colours() const { return thread_colours_; }
void Settings::set_thread_colours(bool on) {
    if (on == thread_colours_) return;
    thread_colours_ = on;
    request_save();
}
int Settings::get_sound_override(const std::string& id) const {
    auto it = sound_override_.find(id);
    return it == sound_override_.end() ? 0 : it->second;
}
bool Settings::sound_for(const std::string& id) const {
    return hanabi::session_sound::resolve(hanabi::session_sound::from_int(get_sound_override(id)),
                                          run_chime_, notification_sound_)
        .banner_sound;
}
std::optional<hanabi::session_sound::Tone> Settings::chime_for(const std::string& id) const {
    return hanabi::session_sound::resolve(hanabi::session_sound::from_int(get_sound_override(id)),
                                          run_chime_, notification_sound_)
        .chime;
}
void Settings::set_sound_override(const std::string& id, int mode) {
    if (id.empty()) return;
    const int next = hanabi::session_sound::to_int(hanabi::session_sound::from_int(mode));
    if (next == 0) {
        if (sound_override_.erase(id) == 0) return;
    } else {
        auto it = sound_override_.find(id);
        if (it != sound_override_.end() && it->second == next) return;
        sound_override_[id] = next;
    }
    request_save();
}
bool Settings::has_tool_fold(const std::string& id) const {
    return tool_fold_.find(id) != tool_fold_.end();
}
void Settings::set_tool_fold(const std::string& id, int mode) {
    if (id.empty()) return;
    auto it = tool_fold_.find(id);
    if (it != tool_fold_.end() && it->second == mode) return;  // no churn
    tool_fold_[id] = mode;
    request_save();
}

// ── Preference slots. Each auto-persists (mirrors set_theme) AND marks the
// sync-dirty flag so the loader can push the change to the backend. No-op
// writes are skipped so re-selecting the current value doesn't churn.
int Settings::get_yap_level() const { return yap_level_; }
void Settings::set_yap_level(int level) {
    if (level == yap_level_) return;
    yap_level_ = level;
    settings_dirty_ = true;
    request_save();
}

int Settings::get_auto_archive_days() const { return auto_archive_days_; }
void Settings::set_auto_archive_days(int days) {
    if (days == auto_archive_days_) return;
    auto_archive_days_ = days;
    settings_dirty_ = true;
    request_save();
}

bool Settings::get_notification_sound() const { return notification_sound_; }
int Settings::get_quiet_start_minutes() const { return quiet_start_minutes_; }
int Settings::get_quiet_end_minutes() const { return quiet_end_minutes_; }
void Settings::set_quiet_window(int startMinutes, int endMinutes) {
    if (startMinutes == quiet_start_minutes_ &&
        endMinutes == quiet_end_minutes_)
        return;
    quiet_start_minutes_ = startMinutes;
    quiet_end_minutes_ = endMinutes;
    settings_dirty_ = true;
    request_save();
}
void Settings::set_notification_sound(bool on) {
    if (on == notification_sound_) return;
    notification_sound_ = on;
    settings_dirty_ = true;
    request_save();
}

const std::string& Settings::get_transcript_width() const { return transcript_width_; }
void Settings::set_transcript_width(const std::string& choice) {
    std::string tw = choice;
    if (tw != "fit" && tw != "comfortable" && tw != "wide" && tw != "full") tw = "fit";
    if (tw == transcript_width_ && transcript_width_chosen_) return;
    transcript_width_ = tw;
    transcript_width_chosen_ = true;
    request_save();
}

bool Settings::get_show_timestamps() const { return show_timestamps_; }
void Settings::set_show_timestamps(bool on) {
    if (on == show_timestamps_) return;
    show_timestamps_ = on;
    request_save();
}

bool Settings::get_mark_status() const { return mark_status_; }
void Settings::set_mark_status(bool on) {
    if (on == mark_status_) return;
    mark_status_ = on;
    request_save();
}
bool Settings::get_mark_pin() const { return mark_pin_; }
void Settings::set_mark_pin(bool on) {
    if (on == mark_pin_) return;
    mark_pin_ = on;
    request_save();
}
bool Settings::get_mark_muted_bell() const { return mark_muted_bell_; }
void Settings::set_mark_muted_bell(bool on) {
    if (on == mark_muted_bell_) return;
    mark_muted_bell_ = on;
    request_save();
}
bool Settings::get_mark_archive() const { return mark_archive_; }
void Settings::set_mark_archive(bool on) {
    if (on == mark_archive_) return;
    mark_archive_ = on;
    request_save();
}
bool Settings::get_mark_last_updated() const { return mark_last_updated_; }
void Settings::set_mark_last_updated(bool on) {
    if (on == mark_last_updated_) return;
    mark_last_updated_ = on;
    request_save();
}
bool Settings::get_mark_subagent_total() const { return mark_subagent_total_; }
void Settings::set_mark_subagent_total(bool on) {
    if (on == mark_subagent_total_) return;
    mark_subagent_total_ = on;
    request_save();
}
bool Settings::get_mark_working_subagents() const { return mark_working_subagents_; }
void Settings::set_mark_working_subagents(bool on) {
    if (on == mark_working_subagents_) return;
    mark_working_subagents_ = on;
    request_save();
}

bool Settings::get_bare_replies() const { return bare_replies_; }
void Settings::set_bare_replies(bool on) {
    if (on == bare_replies_) return;
    bare_replies_ = on;
    request_save();
}

bool Settings::get_find_newest_first() const { return find_newest_first_; }
void Settings::set_find_newest_first(bool on) {
    if (on == find_newest_first_) return;
    find_newest_first_ = on;
    request_save();
}

bool Settings::get_auto_name_threads() const { return auto_name_threads_; }
void Settings::set_auto_name_threads(bool on) {
    if (on == auto_name_threads_) return;
    auto_name_threads_ = on;
    request_save();
}

const std::map<std::string, Settings::SlashUsage>& Settings::get_slash_usage() const {
    return slash_usage_;
}
void Settings::note_slash_use(const std::string& name, std::int64_t now, double decayed_score) {
    slash_usage_[name] = {decayed_score + 1.0, now};
    while (slash_usage_.size() > 100) {
        const auto oldest = std::min_element(
            slash_usage_.begin(), slash_usage_.end(),
            [](const auto& a, const auto& b) { return a.second.updated < b.second.updated; });
        slash_usage_.erase(oldest);
    }
    request_save();
}
const std::vector<hanabi::templates::Template>& Settings::get_templates() const {
    return templates_;
}
std::string Settings::add_template(std::string_view rawName, std::string_view text,
                                   const std::vector<std::string_view>& builtins) {
    const std::string name = hanabi::templates::normalized_name(rawName);
    std::string why = hanabi::templates::refusal(name, text, templates_, builtins);
    if (!why.empty()) return why;
    templates_.push_back({name, std::string(text)});
    request_save();
    return {};
}
void Settings::remove_template(std::string_view name) {
    const auto before = templates_.size();
    std::erase_if(templates_, [&](const auto& t) { return t.name == name; });
    if (templates_.size() != before) request_save();
}

std::optional<bool> Settings::get_native_diffs_choice() const {
    return native_diffs_chosen_ ? std::optional<bool>(native_diffs_) : std::nullopt;
}
void Settings::set_native_diffs(bool on) {
    if (native_diffs_chosen_ && on == native_diffs_) return;
    native_diffs_ = on;
    native_diffs_chosen_ = true;
    request_save();
}
bool Settings::get_tasks_in_companion() const { return tasks_in_companion_; }
void Settings::set_tasks_in_companion(bool on) {
    if (on == tasks_in_companion_) return;
    tasks_in_companion_ = on;
    request_save();
}
const std::string& Settings::get_open_items_in() const { return open_items_in_; }
void Settings::set_open_items_in(std::string where) {
    if (where != "overlay" && where != "browser") where = "split";
    if (where == open_items_in_) return;
    open_items_in_ = std::move(where);
    request_save();
}
const std::string& Settings::get_companions_json() const { return companions_json_; }
void Settings::set_companions_json(std::string json) {
    if (json == companions_json_) return;
    companions_json_ = std::move(json);
    request_save();
}
const std::vector<std::string>& Settings::get_store_urls() const { return store_urls_; }
void Settings::set_store_urls(std::vector<std::string> urls) {
    if (urls == store_urls_) return;
    store_urls_ = std::move(urls);
    request_save();
}
const std::string& Settings::get_plugin_installs_json() const { return plugin_installs_json_; }
void Settings::set_plugin_installs_json(std::string json) {
    if (json == plugin_installs_json_) return;
    plugin_installs_json_ = std::move(json);
    request_save();
}
const std::string& Settings::get_plugin_storage_json() const { return plugin_storage_json_; }
void Settings::set_plugin_storage_json(std::string json) {
    if (json == plugin_storage_json_) return;
    plugin_storage_json_ = std::move(json);
    request_save();
}

bool Settings::get_capture_hotkey_enabled() const { return capture_hotkey_enabled_; }
void Settings::set_capture_hotkey_enabled(bool on) {
    if (on == capture_hotkey_enabled_) return;
    capture_hotkey_enabled_ = on;
    request_save();
}

bool Settings::get_capture_app_text() const { return capture_app_text_; }
void Settings::set_capture_app_text(bool on) {
    if (on == capture_app_text_) return;
    capture_app_text_ = on;
    request_save();
}

int Settings::get_account_autocompact() const { return account_autocompact_; }
void Settings::set_account_autocompact(int pct) {
    if (pct < 25 || pct > 90) pct = 0;
    if (pct == account_autocompact_) return;
    account_autocompact_ = pct;
    request_save();
}

int Settings::get_pins_migrated_version() const { return pins_migrated_version_; }
void Settings::set_pins_migrated_version(int v) {
    if (v == pins_migrated_version_) return;
    pins_migrated_version_ = v;
    request_save();
}

const std::string& Settings::get_sort_order() const { return sort_order_; }
bool Settings::sort_uses_created_at() const { return sort_order_ != "activity"; }
void Settings::set_sort_order(const std::string& order) {
    const std::string next =
        order == "oldest" || order == "newest" ? order : std::string("activity");
    if (next == sort_order_) return;
    sort_order_ = next;
    request_save();
}

const std::string& Settings::get_artifacts_scope() const { return artifacts_scope_; }
void Settings::set_artifacts_scope(const std::string& scope) {
    const std::string next = scope == "mac" ? "mac" : "open";
    if (next == artifacts_scope_) return;
    artifacts_scope_ = next;
    request_save();
}
const std::string& Settings::get_artifacts_sort() const { return artifacts_sort_; }
void Settings::set_artifacts_sort(const std::string& sort) {
    if (sort == artifacts_sort_) return;
    artifacts_sort_ = sort;  // the library model reads unknown words as newest
    request_save();
}
const std::string& Settings::get_artifacts_kinds() const { return artifacts_kinds_; }
void Settings::set_artifacts_kinds(const std::string& kinds) {
    if (kinds == artifacts_kinds_) return;
    artifacts_kinds_ = kinds;
    request_save();
}

std::string Settings::get_icon_set() const { return icon_set_; }
void Settings::set_icon_set(const std::string& s) {
    const std::string v = s == "faces" ? "faces" : "normal";
    if (v == icon_set_) return;
    icon_set_ = v;
    request_save();
}

std::string Settings::get_session_grouping() const { return session_grouping_; }
void Settings::set_session_grouping(const std::string& g) {
    const std::string v =
        (g == "folder" || g == "status" || g == "flat" || g == "origin" || g == "node")
            ? g
            : std::string("space");
    if (v == session_grouping_) return;
    session_grouping_ = v;
    request_save();
}
bool Settings::get_only_ungrouped() const { return only_ungrouped_; }
void Settings::set_only_ungrouped(bool on) {
    if (on == only_ungrouped_) return;
    only_ungrouped_ = on;
    request_save();
}

bool Settings::get_context_detail() const { return context_detail_; }
void Settings::set_context_detail(bool on) {
    if (on == context_detail_) return;
    context_detail_ = on;
    request_save();
}

bool Settings::get_disclosure_chips_open() const { return disclosure_chips_open_; }
void Settings::set_disclosure_chips_open(bool on) {
    if (on == disclosure_chips_open_) return;
    disclosure_chips_open_ = on;
    request_save();
}
bool Settings::get_chip_subagents() const { return chip_subagents_; }
void Settings::set_chip_subagents(bool on) {
    if (on == chip_subagents_) return;
    chip_subagents_ = on;
    request_save();
}

bool Settings::get_chip_nodes() const { return chip_nodes_; }
void Settings::set_chip_nodes(bool on) {
    if (on == chip_nodes_) return;
    chip_nodes_ = on;
    request_save();
}

bool Settings::get_chip_model() const { return chip_model_; }
void Settings::set_chip_model(bool on) {
    if (on == chip_model_) return;
    chip_model_ = on;
    request_save();
}

bool Settings::get_chip_context() const { return chip_context_; }
void Settings::set_chip_context(bool on) {
    if (on == chip_context_) return;
    chip_context_ = on;
    request_save();
}

bool Settings::get_chip_skills() const { return chip_skills_; }
void Settings::set_chip_skills(bool on) {
    if (on == chip_skills_) return;
    chip_skills_ = on;
    request_save();
}

bool Settings::get_chip_changes() const { return chip_changes_; }
void Settings::set_chip_changes(bool on) {
    if (on == chip_changes_) return;
    chip_changes_ = on;
    request_save();
}

bool Settings::get_chip_plan() const { return chip_plan_; }
void Settings::set_chip_plan(bool on) {
    if (on == chip_plan_) return;
    chip_plan_ = on;
    request_save();
}

bool Settings::get_thinking_open_by_default() const {
    return thinking_open_by_default_;
}
void Settings::set_thinking_open_by_default(bool on) {
    if (on == thinking_open_by_default_) return;
    thinking_open_by_default_ = on;
    request_save();
}

bool Settings::get_deliveries_open_by_default() const {
    return deliveries_open_by_default_;
}
void Settings::set_deliveries_open_by_default(bool on) {
    if (on == deliveries_open_by_default_) return;
    deliveries_open_by_default_ = on;
    request_save();
}

int Settings::get_theme_rotate_secs() const { return theme_rotate_secs_; }
void Settings::set_theme_rotate_secs(int secs) {
    if (secs < 0) secs = 0;
    if (secs == theme_rotate_secs_) return;
    theme_rotate_secs_ = secs;
    request_save();
}

bool Settings::get_show_finished_subagents() const {
    return show_finished_subagents_;
}
void Settings::set_show_finished_subagents(bool on) {
    if (on == show_finished_subagents_) return;
    show_finished_subagents_ = on;
    request_save();
}
bool Settings::get_subagent_sidebar_open() const {
    return subagent_sidebar_open_;
}
void Settings::set_subagent_sidebar_open(bool on) {
    if (on == subagent_sidebar_open_) return;
    subagent_sidebar_open_ = on;
    request_save();
}

bool Settings::get_show_date_dividers() const { return show_date_dividers_; }
void Settings::set_show_date_dividers(bool on) {
    if (on == show_date_dividers_) return;
    show_date_dividers_ = on;
    request_save();
}

bool Settings::get_show_reasoning() const { return show_reasoning_; }
void Settings::set_show_reasoning(bool on) {
    if (on == show_reasoning_) return;
    show_reasoning_ = on;
    request_save();
}

bool Settings::get_compress_runs() const { return compress_runs_; }
void Settings::set_compress_runs(bool on) {
    if (on == compress_runs_) return;
    compress_runs_ = on;
    request_save();
}
const std::string& Settings::get_tool_calls_in_chat() const {
    return tool_calls_in_chat_;
}
void Settings::set_tool_calls_in_chat(const std::string& mode) {
    const std::string next(hanabi::transcript_display::tools_id(
        hanabi::transcript_display::tools_from(mode)));
    if (next == tool_calls_in_chat_) return;
    tool_calls_in_chat_ = next;
    request_save();
}
const std::string& Settings::get_response_streaming() const {
    return response_streaming_;
}
void Settings::set_response_streaming(const std::string& mode) {
    const std::string next(hanabi::transcript_display::streaming_id(
        hanabi::transcript_display::streaming_from(mode)));
    if (next == response_streaming_) return;
    response_streaming_ = next;
    request_save();
}
bool Settings::get_fold_background_updates() const {
    return fold_background_updates_;
}
void Settings::set_fold_background_updates(bool on) {
    if (on == fold_background_updates_) return;
    fold_background_updates_ = on;
    request_save();
}
bool Settings::get_render_math() const { return render_math_; }
void Settings::set_render_math(bool on) {
    if (on == render_math_) return;
    render_math_ = on;
    request_save();
}
bool Settings::get_open_at_last_message() const {
    return open_at_last_message_;
}
void Settings::set_open_at_last_message(bool on) {
    if (on == open_at_last_message_) return;
    open_at_last_message_ = on;
    request_save();
}
bool Settings::get_fold_long_messages() const { return fold_long_messages_; }
void Settings::set_fold_long_messages(bool on) {
    if (on == fold_long_messages_) return;
    fold_long_messages_ = on;
    request_save();
}

const std::string& Settings::get_memory_backend() const {
    return memory_backend_;
}
void Settings::set_memory_backend(const std::string& backend) {
    if (backend == memory_backend_) return;
    memory_backend_ = backend;
    settings_dirty_ = true;
    request_save();
}

const std::string& Settings::get_default_model() const {
    return default_model_;
}
void Settings::set_default_model(const std::string& model) {
    if (model == default_model_) return;
    default_model_ = model;
    settings_dirty_ = true;
    request_save();
}

const std::string& Settings::get_send_key() const { return send_key_; }
void Settings::set_send_key(const std::string& key) {
    // Only the two tokens the app knows. A settings.json hand-edited to
    // something else would otherwise leave the composer with no send key at
    // all, which reads as a dead Return key with nothing to point at.
    const std::string next = (key == hanabi::kSendKeyCmdReturn)
                                 ? hanabi::kSendKeyCmdReturn
                                 : hanabi::kSendKeyReturn;
    if (next == send_key_) return;
    send_key_ = next;
    request_save();
}

const std::string& Settings::get_default_effort() const {
    return default_effort_;
}

hanabi::shortcuts::Shortcut Settings::get_shortcut(
    hanabi::shortcuts::Command command) const {
    const std::size_t at = hanabi::shortcuts::index(command);
    if (custom_shortcuts_[at].has_value()) return *custom_shortcuts_[at];
    return hanabi::shortcuts::definition(command).shortcut;
}

hanabi::shortcuts::Bindings Settings::get_shortcuts() const {
    auto out = hanabi::shortcuts::defaults();
    for (std::size_t i = 0; i < custom_shortcuts_.size(); ++i)
        if (custom_shortcuts_[i].has_value()) out[i] = *custom_shortcuts_[i];
    return out;
}

hanabi::shortcuts::Validation Settings::set_shortcut(
    hanabi::shortcuts::Command command,
    hanabi::shortcuts::Shortcut shortcut) {
    const auto result =
        hanabi::shortcuts::validate(command, shortcut, get_shortcuts());
    if (!result.ok) return result;
    const std::size_t at = hanabi::shortcuts::index(command);
    const auto default_shortcut =
        hanabi::shortcuts::definition(command).shortcut;
    if (get_shortcut(command) == shortcut) return result;
    custom_shortcuts_[at] =
        shortcut == default_shortcut
            ? std::optional<hanabi::shortcuts::Shortcut>{}
            : std::optional<hanabi::shortcuts::Shortcut>{shortcut};
    ++shortcut_revision_;
    request_save();
    return result;
}

bool Settings::get_shortcut_enabled(
    hanabi::shortcuts::Command command) const {
    return !shortcut_off_[hanabi::shortcuts::index(command)];
}

void Settings::set_shortcut_enabled(hanabi::shortcuts::Command command,
                                    bool on) {
    const std::size_t at = hanabi::shortcuts::index(command);
    if (shortcut_off_[at] == !on) return;
    shortcut_off_[at] = !on;
    ++shortcut_revision_;
    request_save();
}

bool Settings::shortcuts_are_default() const {
    for (const auto& shortcut : custom_shortcuts_)
        if (shortcut.has_value()) return false;
    for (const bool off : shortcut_off_)
        if (off) return false;
    for (const auto& shortcut : custom_globals_)
        if (shortcut.has_value()) return false;
    for (const bool off : global_off_)
        if (off) return false;
    return true;
}

hanabi::shortcuts::Shortcut Settings::get_global_shortcut(
    hanabi::globals::Slot slot) const {
    const std::size_t at = hanabi::globals::index(slot);
    if (custom_globals_[at].has_value()) return *custom_globals_[at];
    return hanabi::globals::definition(slot).shortcut;
}

void Settings::set_global_shortcut(hanabi::globals::Slot slot,
                                   hanabi::shortcuts::Shortcut shortcut) {
    const std::size_t at = hanabi::globals::index(slot);
    if (get_global_shortcut(slot) == shortcut) return;
    custom_globals_[at] =
        shortcut == hanabi::globals::definition(slot).shortcut
            ? std::optional<hanabi::shortcuts::Shortcut>{}
            : std::optional<hanabi::shortcuts::Shortcut>{shortcut};
    ++shortcut_revision_;
    request_save();
}

bool Settings::get_global_enabled(hanabi::globals::Slot slot) const {
    return !global_off_[hanabi::globals::index(slot)];
}

void Settings::set_global_enabled(hanabi::globals::Slot slot, bool on) {
    const std::size_t at = hanabi::globals::index(slot);
    if (global_off_[at] == !on) return;
    global_off_[at] = !on;
    ++shortcut_revision_;
    request_save();
}

hanabi::globals::Requests Settings::get_global_requests() const {
    hanabi::globals::Requests out;
    for (const auto& item : hanabi::globals::kDefinitions) {
        const std::size_t at = hanabi::globals::index(item.slot);
        out[at] = hanabi::globals::Request{get_global_shortcut(item.slot),
                                           get_global_enabled(item.slot)};
    }
    return out;
}

void Settings::clear_shortcut(hanabi::shortcuts::Command command) {
    const std::size_t at = hanabi::shortcuts::index(command);
    if (!custom_shortcuts_[at].has_value()) return;
    custom_shortcuts_[at].reset();
    ++shortcut_revision_;
    request_save();
}

void Settings::reset_shortcuts() {
    bool changed = false;
    for (auto& shortcut : custom_shortcuts_) {
        if (shortcut.has_value()) changed = true;
        shortcut.reset();
    }
    for (bool& off : shortcut_off_) {
        if (off) changed = true;
        off = false;
    }
    for (auto& shortcut : custom_globals_) {
        if (shortcut.has_value()) changed = true;
        shortcut.reset();
    }
    for (bool& off : global_off_) {
        if (off) changed = true;
        off = false;
    }
    if (!changed) return;
    ++shortcut_revision_;
    request_save();
}

std::uint64_t Settings::shortcut_revision() const {
    return shortcut_revision_;
}

const std::vector<hanabi::keybindings::Rule>& Settings::keybinding_rules() const {
    return keybinding_rules_;
}

const std::vector<std::string>& Settings::keybinding_warnings() const {
    return keybinding_warnings_;
}

std::uint64_t Settings::font_revision() const { return font_revision_; }

void Settings::set_default_effort(const std::string& effort) {
    if (effort == default_effort_) return;
    default_effort_ = effort;
    // Deliberately NOT marking the sync dirty: nothing in the pushed payload
    // carries effort yet (src/ui/effort_menu.h), so flagging it would send a
    // preference push that says nothing new.
    request_save();
}

bool Settings::is_settings_dirty() const { return settings_dirty_; }
void Settings::mark_settings_dirty() { settings_dirty_ = true; }
void Settings::clear_settings_dirty() { settings_dirty_ = false; }

// --- Appearance from outside this store ------------------------------------
//
// One rule for both sources: a value applies when the record doesn't hold
// it, and the record then holds it. Everything else follows. A first
// launch takes the file whole, a relaunch with the same file changes
// nothing whatever the reader did in Settings meanwhile, and an edit to
// one key applies that key alone.

namespace {

// Exact enough that 0.9 and 0.9000000001 aren't the same edit, and stable
// across a round trip through JSON.
std::string scale_record(double value) {
    char out[32];
    std::snprintf(out, sizeof(out), "%.17g", value);
    return out;
}

}  // namespace

bool Settings::apply_appearance_file(
    const hanabi::appearance_file::Overrides& file) {
    // What the file says now, as record entries. A key it no longer names
    // simply isn't here, which is what forgets it below.
    std::map<std::string, std::string> said;
    if (file.theme) said["theme"] = *file.theme;
    if (file.background_kind) said["background_kind"] = *file.background_kind;
    if (file.shader_preset) said["shader_preset"] = *file.shader_preset;
    if (file.text_scale) said["text_scale"] = scale_record(*file.text_scale);
    if (file.icon_theme) said["icon_theme"] = *file.icon_theme;
    if (file.per_thread_themes)
        for (const auto& [id, choice] : *file.per_thread_themes)
            said["thread:" + id] = choice;

    const auto changed = [&](const std::string& key) {
        const auto now = said.find(key);
        if (now == said.end()) return false;
        const auto seen = appearance_file_applied_.find(key);
        return seen == appearance_file_applied_.end() ||
               seen->second != now->second;
    };

    bool moved = false;
    if (changed("theme")) {
        theme_ = *file.theme;
        moved = true;
    }
    if (changed("text_scale")) {
        text_scale_ = hanabi::text_zoom::sanitize(*file.text_scale);
        moved = true;
    }
    if (changed("icon_theme")) {
        icon_set_ = *file.icon_theme;
        moved = true;
    }
    // The kind and the preset share one stored background, so whichever
    // of them somebody edited last is the one that shows. Both moving at
    // once is a whole new backdrop, and the kind says what it is.
    const bool kind_moved = changed("background_kind");
    const bool preset_moved = changed("shader_preset");
    if (kind_moved || preset_moved) {
        background_ =
            preset_moved && !kind_moved
                ? *file.shader_preset
                : hanabi::appearance_file::background_for(
                      background_, file.background_kind, file.shader_preset);
        moved = true;
    }
    if (file.per_thread_themes)
        for (const auto& [id, choice] : *file.per_thread_themes) {
            if (!changed("thread:" + id)) continue;
            if (choice.empty()) session_theme_.erase(id);
            else session_theme_[id] = choice;
            moved = true;
        }

    // This file owns every record entry except an imported layout's, so
    // a key deleted from it leaves the record too.
    for (auto it = appearance_file_applied_.begin();
         it != appearance_file_applied_.end();) {
        if (it->first.rfind("layout:", 0) != 0 && !said.count(it->first)) {
            it = appearance_file_applied_.erase(it);
            moved = true;
        } else {
            ++it;
        }
    }
    for (const auto& [key, value] : said)
        if (appearance_file_applied_[key] != value) {
            appearance_file_applied_[key] = value;
            moved = true;
        }
    if (moved) write_save_file();
    return moved;
}

bool Settings::apply_imported_thread_themes(
    const std::map<std::string, std::string>& stored,
    const hanabi::appearance_file::Overrides& file) {
    bool moved = false;
    for (const auto& [id, choice] : stored) {
        // The settings file is the reader writing this client's own
        // vocabulary on purpose; a layout is somebody else's document.
        // Where both name a thread, the file decides and the layout's
        // name isn't recorded either, so removing the file's entry lets
        // the layout have its say on a later launch.
        if (file.per_thread_themes && file.per_thread_themes->count(id)) {
            moved = appearance_file_applied_.erase("layout:" + id) != 0 || moved;
            continue;
        }
        const std::string key = "layout:" + id;
        const auto seen = appearance_file_applied_.find(key);
        if (seen != appearance_file_applied_.end() && seen->second == choice)
            continue;
        session_theme_[id] = choice;
        appearance_file_applied_[key] = choice;
        moved = true;
    }
    // An import that stopped naming a thread's theme forgets it, the way
    // a deleted key does.
    for (auto it = appearance_file_applied_.begin();
         it != appearance_file_applied_.end();) {
        const bool layout = it->first.rfind("layout:", 0) == 0;
        if (layout && !stored.count(it->first.substr(7))) {
            it = appearance_file_applied_.erase(it);
            moved = true;
        } else {
            ++it;
        }
    }
    if (moved) write_save_file();
    return moved;
}

const std::vector<Settings::LaunchSetup>& Settings::get_launch_setups() const {
    return launch_setups_;
}
void Settings::add_launch_setup(LaunchSetup setup) {
    for (auto& x : launch_setups_)
        if (x.name == setup.name) { x = std::move(setup); request_save(); return; }
    launch_setups_.push_back(std::move(setup));
    if (launch_setups_.size() > 20) launch_setups_.erase(launch_setups_.begin());
    request_save();
}
void Settings::remove_launch_setup(std::string_view name) {
    launch_setups_.erase(std::remove_if(launch_setups_.begin(), launch_setups_.end(),
                                        [&](const LaunchSetup& x) { return x.name == name; }),
                         launch_setups_.end());
    request_save();
}
