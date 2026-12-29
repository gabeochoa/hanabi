#pragma once

#include <afterhours/src/singleton.h>

#include "appearance_overrides.h"
#include "core/thread_settlement.h"
#include "shortcuts.h"
#include "message_index_limits.h"
#include "transcript_cache_limits.h"
#include "global_hotkeys.h"
#include "keybindings.h"
#include "quit_confirmation.h"
#include "ui/session_sound.h"
#include "util/notification_prefs.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ui/saved_views_codec.h"
#include "ui/composer_templates.h"

// Minimal persisted settings: window geometry, theme mode, and the open-tab
// set (session ids + which one is active) so a launch restores exactly where
// the user left off. Stored as JSON next to the platform config dir.

namespace hanabi {

// The two send-key choices, as they are written into settings.json.
inline constexpr const char* kSendKeyReturn = "return";
inline constexpr const char* kSendKeyCmdReturn = "cmd-return";

inline std::string normalize_font_choice(std::string_view value) {
    if (value == "hyperlegible" || value == "system")
        return std::string(value);
    return "default";
}

inline std::string normalize_font_weight(std::string_view value) {
    if (value == "medium" || value == "semibold" || value == "bold")
        return std::string(value);
    return "regular";
}

// A code family by key, or empty for a reader who never chose. The list is
// the reference's, but only as keys: whether this Mac has Source Code Pro
// is the font loader's question, and a choice carried from a Mac that had
// it stays stored here rather than being rewritten to whatever loaded.
inline std::string normalize_code_font(std::string_view value) {
    if (value == "source_code_pro" || value == "fira_code" ||
        value == "jetbrains_mono" || value == "menlo" || value == "monaco" ||
        value == "mac_mono")
        return std::string(value);
    return "";
}

// A side's body weight. Light belongs here and not in the emphasis
// preference above, because this names the face prose draws in rather than
// how much heavier emphasis gets.
inline std::string normalize_side_font_weight(std::string_view value) {
    if (value == "light" || value == "medium" || value == "semibold" ||
        value == "bold")
        return std::string(value);
    return "regular";
}

// What an Enter keypress MEANS, given the configured send key and whether Cmd
// was held at the moment of the press. This is the whole of the decision, in
// one pure function, deliberately away from the composer: the composer's
// submit listener is attached with addComponentIfMissing, so whatever it
// decides is frozen on the frame the field was born and every later Enter
// re-runs a stale answer (that bug shipped once, and the ENTER-TO-SEND comment
// in render_composer is its scar tissue). The listener reports the two facts;
// this decides; and because it is pure it can be asserted directly in
// tests/unit/test_settings.cpp, where a UI test cannot go — the harness cannot
// synthesise a Cmd chord at all (afterhours_gaps.md #49).
//
// Under "return" Cmd+Return sends as well: fingers trained on other apps reach
// for it, and refusing it would only look broken. Shift+Return and
// Option+Return break the line in both modes, the way the reference's own
// return rule has it. Option only breaks it on its own: Command-Option is a
// send chord, so taking that one too would turn "send now" into a newline.
inline bool enter_sends(const std::string& sendKey, bool cmdHeld,
                        bool shiftHeld = false, bool optionHeld = false) {
    if (shiftHeld || (optionHeld && !cmdHeld)) return false;
    return sendKey == kSendKeyCmdReturn ? cmdHeld : true;
}

// ── The split divider's limits ──────────────────────────────────────────
// Here rather than beside the pane state, because BOTH sides need them and
// two copies of a limit drift: the drag clamps as it writes, and the loader
// clamps again as it reads a file that may have been hand-edited, truncated
// by a crash, or written by a future build with different limits. One
// definition, both call sites, and a pure function a test can drive.
inline constexpr float kSplitMinRatio = 0.2f;
inline constexpr float kSplitMaxRatio = 0.8f;
inline float clamp_split_ratio(float r) {
    // NaN fails both comparisons and falls through to the midpoint, which is
    // the answer that cannot produce a zero-width pane.
    if (!(r >= kSplitMinRatio))
        return r > kSplitMaxRatio ? kSplitMaxRatio : kSplitMinRatio;
    if (r > kSplitMaxRatio) return kSplitMaxRatio;
    return r;
}

// The pane focus ring's strength, as a percent. The token prices the ring
// from 0.5 to 1.5 and defaults to 1.0 (ui/design_tokens.h
// stroke::pane_focus_width), so the stored percent is that range with the
// point taken out: 50 to 150, 100 by default. Both the setter and the loader
// clamp, because a hand-edited file shouldn't be able to draw a ring the
// token never offered.
inline constexpr int kPaneRingStrengthMinPercent = 50;
inline constexpr int kPaneRingStrengthMaxPercent = 150;
inline constexpr int kPaneRingStrengthDefaultPercent = 100;
inline int clamp_pane_ring_strength_percent(int percent) {
    if (percent < kPaneRingStrengthMinPercent) return kPaneRingStrengthMinPercent;
    if (percent > kPaneRingStrengthMaxPercent) return kPaneRingStrengthMaxPercent;
    return percent;
}
inline double pane_ring_strength_ratio(int percent) {
    return static_cast<double>(clamp_pane_ring_strength_percent(percent)) / 100.0;
}

}  // namespace hanabi

SINGLETON_FWD(Settings)
struct Settings {
    SINGLETON(Settings)

    Settings();
    ~Settings();

    Settings(const Settings&) = delete;
    void operator=(const Settings&) = delete;

    // A pending save reaches disk before a reload reads it, so the newest
    // in-memory state is what the reload sees. False when that save failed:
    // loading the stale file over it would be the one way to lose it.
    bool load_save_file();
    // The immediate write, for the callers that are about to quit, switch
    // backends, or read the file back. Setters don't call this; they ask
    // for a save and the frame loop makes one write of the burst.
    void write_save_file();

    // ── The coalescing save ─────────────────────────────────────────────
    // Serialising the populated file cost a settings click about
    // 1.4-1.7 ms of CPU in the click sweep (docs/perf/CLICKS.md), and a
    // divider drag asked for it sixty times a second. A setter now only
    // moves a deadline: one pending save, newest state wins because the
    // write serialises the fields as they stand when it runs, and the
    // oldest unsaved change still bounds how long a steady burst can
    // keep the file stale. Everything here runs on the frame thread, the
    // thread the setters already ran on, so no snapshot can race a
    // mutation. A failed write says so once, keeps the save pending, and
    // retries on the retry clock instead of every frame.
    static constexpr std::chrono::milliseconds kSaveDelay{250};
    static constexpr std::chrono::milliseconds kSaveMaxDelay{1000};
    static constexpr std::chrono::milliseconds kSaveRetryDelay{2000};
    // When a change at `now` makes the save due, given the oldest
    // unsaved change: quiet for kSaveDelay, never past kSaveMaxDelay.
    static std::chrono::steady_clock::time_point save_due_after(
        std::chrono::steady_clock::time_point firstPending,
        std::chrono::steady_clock::time_point now) {
        const auto quiet = now + kSaveDelay;
        const auto bound = firstPending + kSaveMaxDelay;
        return quiet < bound ? quiet : bound;
    }
    void drive_settings_save();
    void drive_settings_save_at(std::chrono::steady_clock::time_point now);
    bool settings_save_pending() const { return save_pending_; }
    std::uint64_t settings_file_writes() const { return save_writes_; }
    bool export_to(const std::string& path);
    struct ImportPreview {
        std::string error;
        std::vector<std::string> keys;
        // "theme: dark -> light" lines, and how many replace a choice this
        // Mac already made. A preview that names four keys and counts the
        // rest is not something a reader can press Apply on.
        std::vector<std::string> changes;
        int replacing = 0;
    };
    ImportPreview import_preview(const std::string& path);
    std::string import_from(const std::string& path);
    // The file as it was before the last import, kept beside it. Applying
    // an import is only safe to press when it can be taken back.
    bool has_import_undo() const;
    std::string undo_import();

    int get_window_width() const;
    int get_window_height() const;
    void set_window_geometry(int w, int h);

    const std::string& get_last_session() const;
    void set_last_session(const std::string& id);

    // Open tabs (ordered session ids) + which one was active.
    const std::vector<std::string>& get_open_tabs() const;
    const std::string& get_active_tab() const;
    // Which of the open tabs are pinned (a subset of get_open_tabs()).
    const std::vector<std::string>& get_pinned_tabs() const;
    void set_open_tabs(std::vector<std::string> ids, std::string activeId,
                       std::vector<std::string> pinnedIds = {});
    const std::string& get_tab_layout() const;
    void set_tab_layout(std::string layoutJson);
    // Station layout (iss-xxxx, the reference 834d2fafb283): false = Classic
    // (tab strip only), true = Station (workspace bar + session chips above
    // the tabs, Cmd+1-9 selects workspaces). Client-local, auto-persists.
    bool get_station_layout() const;
    void set_station_layout(bool on);
    const std::string& get_workspaces_json() const;
    void set_workspaces_json(std::string json);

    // ── Split view ──────────────────────────────────────────────────────
    // Whether the main pane is split, where the divider sits, and which
    // thread each pane was showing. Machine-local, exactly like the open-tab
    // set beside it and for the same reason: it says how THIS window was
    // arranged, and no server field carries it.
    //
    // The ratio is stored as the LEFT pane's share and clamped on read as
    // well as on write, so a hand-edited or truncated file cannot produce a
    // pane of zero width. A remembered pane thread that no longer exists is
    // no different from a remembered TAB that no longer exists -- the loader
    // fails its fetch and the pane shows the error, which is the behaviour
    // that already exists for tabs.
    //
    // Bounded by construction: two ids, a ratio, a focus index and a boolean,
    // whatever the user does. Unlike last_read (kMaxLastRead), there is nothing
    // here to prune.
    bool get_split_open() const;
    float get_split_ratio() const;
    int get_split_focused_pane() const;
    // Which thread each pane held, index 0 (left) and 1 (right). Empty means
    // that pane had nothing open.
    const std::string& get_split_pane(int index) const;
    void set_split(bool open, float ratio, const std::string& left,
                   const std::string& right,
                   int focusedPane = 0);  // auto-persists

    // Theme mode: "dark" (default) or "light".
    const std::string& get_theme() const;
    void set_theme(const std::string& mode);

    // Appearance from the local .settings.json (appearance_overrides.h),
    // folded into this store rather than layered over it at draw time.
    // The rule is one sentence: a value in the file applies once, when
    // it's new or when somebody edits it, and a later change in the app
    // then stands until the file changes again. What makes that possible
    // is a record of the last value seen for each key -- one entry per
    // key and per thread, so editing one thread's theme can't reapply
    // another's. Removing a key forgets it without undoing anything.
    //
    // Answers whether anything moved, store included.
    bool apply_appearance_file(
        const hanabi::appearance_file::Overrides& file);
    // Theme names an imported layout stored on its items, already read
    // into this store's spelling and only for looks this client files.
    // The same once-per-value rule, with its own record, and a thread the
    // settings file names is the settings file's to decide.
    bool apply_imported_thread_themes(
        const std::map<std::string, std::string>& stored,
        const hanabi::appearance_file::Overrides& file);

    // UI font family and emphasis weight. Client-local only; persisted like
    // theme so both survive relaunch.
    const std::string& get_font_choice() const;
    void set_font_choice(const std::string& font);  // auto-persists
    const std::string& get_font_weight() const;
    void set_font_weight(const std::string& weight);
    // Per-side message typeface. Empty means "follow the app font", which is
    // what every reader has today, so an unset value renders exactly as before.
    const std::string& get_user_font() const;
    void set_user_font(const std::string& key);        // auto-persists
    const std::string& get_assistant_font() const;
    void set_assistant_font(const std::string& key);   // auto-persists
    // Each side's body weight, light through bold. The family beside it may
    // not carry the weight -- the loader's ladder answers that, and the
    // choice stays stored for a family that does.
    const std::string& get_side_font_weight(bool user) const;
    void set_side_font_weight(bool user, const std::string& weight);
    // The code face and its explicit size. Both empty/zero until a reader
    // chooses: hanabi has no code-viewer setting to match, so unset means
    // the bundled face at the 13 reference size, and saying that plainly
    // beats inventing an automatic choice. The size is a ratio rather
    // than a drawn size, which is why the loader resolves it.
    const std::string& get_code_font() const;
    void set_code_font(const std::string& key);        // auto-persists
    int get_code_font_size() const;                    // 0 when unset
    void set_code_font_size(int points);               // held to 10-20, 0 clears

    // Custom colours: which NAMED swatch the accent family and the find
    // highlight use ("default" = the palette's own colour). A key, not a hex
    // value — each swatch carries a dark and a light colour, so one choice
    // stays readable on both palettes (src/ui/theme.h). Client-local like
    // theme and font; the web preferences schema has no colour field.
    const std::string& get_accent_choice() const;
    void set_accent_choice(const std::string& key);  // auto-persists
    const std::string& get_background() const;
    void set_background(const std::string& key);
    const std::string& get_background_dim() const;
    void set_background_dim(const std::string& key);
    // The solid/photo background store (ui/background.h kColours): the solid
    // preset's colour key, and the photo preset's file. Client-local files and
    // keys only; no bytes leave this Mac.
    const std::string& get_background_color() const;
    void set_background_color(const std::string& key);
    const std::string& get_background_photo() const;
    void set_background_photo(const std::string& path);
    const std::string& get_highlight_choice() const;
    void set_highlight_choice(const std::string& key);  // auto-persists
    const std::string& get_settings_pane() const;
    void set_settings_pane(const std::string& slug);  // auto-persists
    // Which named backend endpoint this Mac chose, by id only ("mock" or an
    // id from the local .settings.json). Hosts and credentials stay in that
    // gitignored file; this file only remembers the choice.
    const std::string& get_backend_endpoint() const;
    void set_backend_endpoint(const std::string& id);  // auto-persists
    // The drawer's remembered web panel, by id only. Launch migrates it
    // into a tab once and clears it; the layout document remembers pages
    // from then on.
    const std::string& get_web_panel() const;
    void set_web_panel(const std::string& id);  // auto-persists
    bool get_restore_tabs() const;
    // False only when no settings file existed at load. An older file
    // without the key reads as seen, so an upgrade never opens a tour
    // over work somebody is already doing.
    bool get_seen_welcome() const;
    void set_seen_welcome(bool seen);  // auto-persists
    // One click on a row opens a preview tab the next click can reuse.
    // Off, every open is a kept tab. Default on.
    bool get_preview_tabs() const;
    void set_preview_tabs(bool on);  // auto-persists
    bool get_confirm_quit() const;
    void set_confirm_quit(bool on);
    // What Cmd+Q does (quit_confirmation.h). The old confirm switch
    // stays written alongside it, so a settings file this build saved
    // still says something true to a build that only knows the switch.
    hanabi::quit_confirmation::Mode get_quit_mode() const;
    void set_quit_mode(hanabi::quit_confirmation::Mode mode);
    bool get_escape_stops() const;
    void set_escape_stops(bool on);
    bool get_diff_cards() const;
    void set_diff_cards(bool on);
    // How diffs draw (ui/diff_view.h decides the layout): "stacked" or
    // "split", "red_green" or "blue_orange", and whether a change that
    // only moved whitespace folds into context. Hiding it is on by
    // default, because a formatter touching a whole function shouldn't
    // bury the three lines that actually changed.
    const std::string& get_diff_layout() const;
    void set_diff_layout(const std::string& layout);
    const std::string& get_diff_colors() const;
    void set_diff_colors(const std::string& colors);
    bool get_diff_hide_whitespace() const;
    void set_diff_hide_whitespace(bool on);
    bool get_changed_file_rows() const;
    void set_changed_file_rows(bool on);
    bool get_send_chords() const;
    void set_send_chords(bool on);
    // The standing boundary for a message sent during a run
    // (ui/send_chords.h): "after_tool_round" (the default), "end_of_turn",
    // or "interrupt". The first two follow the account; interrupt has no
    // account spelling and stays here.
    const std::string& get_apply_mode() const;
    void set_apply_mode(const std::string& mode);
    // The experiment registry's stored choices (ui/experiments.h), by case
    // key. Absent is "never chose", which is not the same as the default:
    // a lane that changes a default should move readers who never picked,
    // and only those readers. The map lives here because Settings owns the
    // file; the registry itself is its own header, so a lane adding a case
    // does not need this one.
    std::optional<bool> experiment_choice(const std::string& key) const;
    void set_experiment_choice(const std::string& key, bool on);
    // The live Labs cases, by their Settings row names. The choices stay in
    // the experiments map above: Debug reads that map beside the registry,
    // so a second top-level key would give it a different answer from the
    // feature. Node kinds start on, because the picker shows them today;
    // table tools start off, because a card's own props decide today.
    bool get_node_picker_kinds() const;
    void set_node_picker_kinds(bool on);  // auto-persists
    bool get_element_table_tools() const;
    void set_element_table_tools(bool on);  // auto-persists
    // Pinch to zoom into panes. Two switches arm one piece of machinery,
    // the way the reference files them: the Labs row, and "Double-click
    // tab handle to zoom" in General > Tabs. The reference ships both off
    // because its gate also changes how small panes draw; here the pinch
    // starts on (ui/experiments.h says why) and the double-click stays
    // off, since a press a reader already uses for something else is
    // theirs to reassign. Either switch turns the zoom on, and the
    // double-click itself still answers only to its own.
    bool get_pinch_pane_zoom() const;
    void set_pinch_pane_zoom(bool on);  // auto-persists
    bool get_double_click_tab_handle_zoom() const;
    void set_double_click_tab_handle_zoom(bool on);  // auto-persists
    [[nodiscard]] bool pane_zoom_enabled() const {
        return get_pinch_pane_zoom() || get_double_click_tab_handle_zoom();
    }
    // Where the reader was standing in the layout, in pane_zoom.h's
    // spelling. The reference keeps this in memory and a relaunch returns
    // to the top; here it survives, because a window that reopens somewhere
    // else than where it closed is the thing restore exists to prevent.
    const std::string& get_pane_zoom_path() const;
    void set_pane_zoom_path(const std::string& path);  // auto-persists
    // Triage ships with every command off (ui/inbox_triage.h). The master
    // switch an older install may carry only says how to read that install:
    // the nine commands it had come back on, and the three it never had stay
    // off until the reader asks for them.
    bool get_inbox_triage() const;  // any command on
    void set_inbox_triage(bool on);  // the older nine together; rows use the pair below
    bool get_triage_enabled(const std::string& key) const;
    void set_triage_enabled(const std::string& key, bool on);
    std::string get_triage_binding(const std::string& key) const;
    void set_triage_binding(const std::string& key, const std::string& binding);
    double get_text_scale() const;
    void set_text_scale(double scale);
    double get_side_text_scale(bool user) const;
    void set_side_text_scale(bool user, double scale);
    // The same side size in the points a reader picks, 10-24 in 1pt steps.
    // The stored value stays a scale, so an older Smaller/Larger choice
    // reads as its nearest point size and doesn't move until it's stepped.
    int get_side_text_points(bool user) const;
    void set_side_text_points(bool user, int points);
    int get_line_spacing() const;
    void set_line_spacing(int percent);
    // The outline on the pane that has the keyboard, and how strongly it
    // draws (50-150 percent, 100 by default, which is the token's own
    // strength). Drag and file-drop previews borrow the painter but not
    // this choice: they say where something would land, not where the
    // keyboard is, and turning the ring off shouldn't take that sign away.
    bool get_pane_focus_ring() const;
    void set_pane_focus_ring(bool on);  // auto-persists
    int get_pane_ring_strength() const;
    void set_pane_ring_strength(int percent);  // clamped; auto-persists
    void set_restore_tabs(bool on);  // auto-persists
    // Whether earlier history loads itself, on open and again near the
    // top. Off leaves the resting "Load earlier messages" row to do it
    // when the reader asks. Default on.
    bool get_load_earlier_automatically() const;
    void set_load_earlier_automatically(bool on);  // auto-persists
    // Keep the prompt for the turn under the viewport at the top of the
    // pane, once the prompt itself has scrolled away. Default off: the
    // strip covers a line of transcript, and nobody asked for that until
    // they switch it on.
    bool get_pin_prompt_at_top() const;
    void set_pin_prompt_at_top(bool on);  // auto-persists
    // Mask email and IP addresses on screen, for sharing it. Display
    // only: copy, export and sends carry the real text. Keys mask
    // whether this is on or not.
    bool get_broadcast_mode() const;
    void set_broadcast_mode(bool on);  // auto-persists
    bool get_jump_to_latest() const;
    void set_jump_to_latest(bool on);  // auto-persists
    bool get_show_minimap() const;
    void set_show_minimap(bool on);  // auto-persists
    const std::string& get_minimap_hidden_marks() const;
    void set_minimap_hidden_marks(const std::string& keys);  // auto-persists
    bool get_notifications_enabled() const;
    void set_notifications_enabled(bool on);  // auto-persists
    bool get_run_chime() const;
    void set_run_chime(bool on);  // auto-persists
    bool get_notify_subagents() const;
    void set_notify_subagents(bool on);  // auto-persists
    bool get_notify_finished() const;
    void set_notify_finished(bool on);
    bool get_notify_blocked() const;
    void set_notify_blocked(bool on);
    bool get_notify_waiting() const;
    void set_notify_waiting(bool on);
    bool get_notify_updates() const;
    void set_notify_updates(bool on);
    // The Quiet preset (util/notification_prefs.h). The switches themselves
    // stay the fields above, because account sync and every other reader
    // already speak them; Settings only carries the snapshot Undo needs.
    bool notifications_are_quiet() const;
    bool can_undo_quiet() const;
    void apply_quiet_notifications();
    bool undo_quiet_notifications();
    void apply_default_notifications();
    // Spoken alerts, run music, the Dock badge and the menu-bar chip. Speech
    // kinds are on when unset under an off master, the reference's shape.
    bool get_spoken_alerts() const;
    void set_spoken_alerts(bool on);
    bool get_spoken_blocked() const;
    void set_spoken_blocked(bool on);
    bool get_spoken_waiting() const;
    void set_spoken_waiting(bool on);
    bool get_spoken_finished() const;
    void set_spoken_finished(bool on);
    bool get_run_music() const;
    void set_run_music(bool on);
    bool get_dock_badge() const;
    void set_dock_badge(bool on);
    bool get_menu_bar_counts() const;
    void set_menu_bar_counts(bool on);
    // "Notify me when finished", by thread. Durable, because a run can
    // outlive the launch that armed it; spent the first time that run ends.
    bool finish_watch(const std::string& id) const;
    void set_finish_watch(const std::string& id, bool on);
    std::set<std::string> finish_watches() const;
    // Whether thread titles go into the system-wide Spotlight index.
    // Off stops the sync and clears what this app already put there, the
    // standing new-conversation result included. Default on.
    bool get_spotlight_indexing() const;
    void set_spotlight_indexing(bool on);  // auto-persists
    bool get_send_usage_data() const;
    void set_send_usage_data(bool on);  // auto-persists
    // ── Export destination (Settings -> Data -> Export) ─────────────────
    // Where "Export all" writes the owned Markdown copies. Empty means the
    // built-in default (api::disk_cache::export_dir(), ~/hanabi/threads);
    // a chosen folder is remembered, because picking one every time is the
    // kind of friction that stops people keeping their own copies.
    // Auto-persists (mirrors set_theme). Client-local; never sent anywhere.
    const std::string& get_export_dir() const;
    void set_export_dir(const std::string& dir);  // auto-persists

    // Sidebar collapsed (thin icon rail) vs expanded (full 280px). Persisted so
    // a user who folds the sidebar and quits gets it folded on relaunch (the
    // toggle otherwise lived only in the in-memory LayoutComponent).
    // Auto-persists.
    bool get_sidebar_collapsed() const;
    void set_sidebar_collapsed(bool collapsed);  // auto-persists

    // Which Home shelves ("Waiting on you", "Recent", ...) are folded shut.
    // Keyed by a stable shelf key, not by the visible label, so renaming a
    // heading cannot silently unfold everyone's Home. Auto-persists.
    const std::vector<std::string>& get_collapsed_shelves() const;
    bool is_shelf_collapsed(const std::string& key) const;
    void set_shelf_collapsed(const std::string& key, bool collapsed);

    // Messages that could not be sent because their destination was not a
    // conversation, and which the person has already been shown and
    // acknowledged -- by the message's own local_id, which is stable and
    // unique per composed message. The MESSAGE itself is never removed by
    // this (its text and any files stay in the outbox record); this is only
    // "do not raise that one at me again", and it survives a restart so a
    // notice cannot come back forever. Auto-persists.
    // The shelf: the built-in views plus any the person saved from a
    // filter, in their order, with deleted built-ins remembered so they can
    // be restored. The model lives in ui/saved_views.h; Settings owns only
    // the bytes. `saved_views_mut` marks the file dirty -- call `save_views`
    // after changing the store, or the change is lost at quit.
    // Parents whose children are showing beneath them in the sidebar, by
    // the parent's id -- the reference remembers the fold per thread, so a
    // relaunch finds it as it was left. Auto-persists.
    const std::vector<std::string>& get_expanded_parents() const;
    void set_expanded_parents(std::vector<std::string> ids);

    // Which saved view is lit ("" = a built-in / none). Persisted so a
    // relaunch opens on the view the person was in, the reference's
    // behaviour. Auto-persists.
    const std::string& get_selected_view() const;
    void set_selected_view(const std::string& id);

    // Which built-in panel carves the sidebar list ("home" unless the
    // reader picked another). The panel is sidebar state, not a main-pane
    // destination, so it persists separately from the open tabs.
    const std::string& get_sidebar_panel() const;
    void set_sidebar_panel(const std::string& id);
    // Section folds by section key, so a relaunch doesn't collapse (or
    // unfold) everything the reader arranged.
    const std::vector<std::string>& get_collapsed_sections() const;
    void set_collapsed_sections(std::vector<std::string> keys);
    bool get_show_hidden_sessions() const;
    void set_show_hidden_sessions(bool on);
    const std::string& get_hide_sessions_matching() const;
    void set_hide_sessions_matching(const std::string& pattern);
    bool get_needs_you_first() const;
    void set_needs_you_first(bool on);
    // Search scope, from the one Filter menu and the search panel. Content
    // on; sub-agents and settings off; archived on for an existing install
    // and off for a new one, which is why the member starts false and a
    // settings file without the key reads true.
    bool get_search_content() const;
    void set_search_content(bool on);
    bool get_search_include_subagents() const;
    void set_search_include_subagents(bool on);
    bool get_search_include_settings() const;
    void set_search_include_settings(bool on);
    bool get_search_include_archived() const;
    void set_search_include_archived(bool on);
    bool get_search_panel_live() const;
    void set_search_panel_live(bool on);

    const hanabi::views::Store& saved_views() const;
    hanabi::views::Store& saved_views_mut();
    void save_views();

    bool is_blocked_acknowledged(const std::string& localId) const;
    void set_blocked_acknowledged(const std::string& localId);

    // Quiet hours: minutes since local midnight, half-open [start, end).
    // Equal ends mean "no quiet window" (see util/quiet_hours.h). Persisted as
    // minutes rather than a preset index so a real time picker can replace the
    // presets without migrating anyone's settings. Auto-persists.
    int get_quiet_start_minutes() const;
    int get_quiet_end_minutes() const;
    void set_quiet_window(int startMinutes, int endMinutes);

    // Disk-cache size cap in BYTES. 0 == Unlimited (no eviction). Default 1 GB.
    // The settings modal offers 100 MB / 1 GB / 10 GB / Unlimited; the disk
    // cache trims the oldest data to stay under this after a transcript save
    // (see api::disk_cache::trim_to_cap). Persisted so the choice survives
    // relaunch. Auto-persists (mirrors set_theme).
    std::uint64_t get_cache_cap_bytes() const;
    void set_cache_cap_bytes(std::uint64_t bytes);  // auto-persists

    // Closed conversations kept in memory, and messages kept for each one
    // (transcript_cache_limits.h has the ranges). These are counts, not a
    // byte budget, and the loader applies them to the cache it already
    // holds: shrinking either one gives memory back at once.
    int get_transcript_cache_threads() const;
    void set_transcript_cache_threads(int threads);  // auto-persists
    int get_transcript_cache_messages() const;
    void set_transcript_cache_messages(int messages);  // auto-persists

    // The message index ceiling in accounted bytes, one of the choices
    // in message_index_limits.h. The feeder applies it to the live
    // index, so a smaller choice evicts at once and a larger one reads
    // conversations back in launch order.
    std::uint64_t get_message_index_bytes() const;
    void set_message_index_bytes(std::uint64_t bytes);  // auto-persists

    // Starred session ids (Phase I star toggle). Persisted so a user's stars
    // survive relaunch — otherwise a star flipped in the sidebar is lost on the
    // next launch (it lived only in the in-memory SessionSummary). The set is
    // the source of truth; the loader applies it to freshly-fetched sessions.
    const std::vector<std::string>& get_starred() const;
    bool is_starred(const std::string& id) const;
    void set_starred(const std::string& id, bool starred);  // auto-persists

    // Per-session archive overlay. An id is present only once the user has
    // said something about that thread here, so an absent id means "defer to
    // whatever the backend reported" — see
    // api::SessionSummary::archive_override for why this has to be able to say
    // false as well as true. Machine-local: the per-viewer route that would
    // sync it is not reachable from here.
    std::optional<bool> get_archived(const std::string& id) const;
    void set_archived(const std::string& id, bool archived);  // auto-persists
    // Forget the overlay: the server's archive state rules again (once a
    // write of ours has landed there). Auto-persists.
    void clear_archived(const std::string& id);
    // Muted session ids. Machine-local by design (see SessionSummary::muted),
    // so this is the only place the state lives — there is no server copy to
    // reconcile against, and an id that no longer exists simply never matches.
    bool is_muted(const std::string& id) const;
    void set_muted(const std::string& id, bool muted);  // auto-persists

    // What the reader said about settling individual threads, keyed by
    // id (core/thread_settlement.h). Machine-local like mute, because no
    // backend carries a settled state for another client to agree with.
    // An automatic settlement isn't in here at all -- it's derived from
    // the rules below -- so this map grows with the reader's own acts
    // and an empty record is dropped rather than kept as a tombstone.
    const std::map<std::string, hanabi::settlement::Record>&
    get_thread_settlement() const;
    hanabi::settlement::Record settlement_record(const std::string& id) const;
    void set_settlement_record(const std::string& id,
                               hanabi::settlement::Record record);
    // The idle rule. Off until the reader turns it on: a launch that
    // quietly refiled a sidebar somebody had arranged would be a worse
    // surprise than one more switch, and seven days is waiting in the
    // stepper when they do.
    bool get_auto_settle_idle() const;
    void set_auto_settle_idle(bool on);
    int get_auto_settle_days() const;
    void set_auto_settle_days(int days);  // clamped to the rule's range
    // The rules and records together, against a clock the caller
    // rounded. Cached here because the list, the badges and the rail
    // each ask on every frame, and copying the record map three times
    // a frame to learn nothing had changed is exactly the kind of cost
    // this app keeps measuring itself out of. The linked-change rules
    // stay off: no backend reports a thread's linked change, so a
    // switch for them would be a control over nothing.
    const hanabi::settlement::Inputs& settlement_inputs(std::int64_t now) const;

    // Manual sidebar row order, per folder key: the ids the user has arranged,
    // in the order they left them (see ecs::model::apply_row_order for what a
    // manual order means). Machine-local like mute — it says how THIS list
    // should read here, and no server field carries it. The caller bounds each
    // list at ecs::model::kRowOrderMax, so this never grows with the session
    // count. Auto-persists.
    const std::vector<std::string>& get_row_order(
        const std::string& folder) const;
    const std::map<std::string, std::vector<std::string>>& get_all_row_order()
        const;
    void set_row_order(const std::string& folder,
                       std::vector<std::string> ids);  // auto-persists
    // How much of a tool call a thread shows by default (hanabi::fold::Mode as
    // an int — see src/ui/fold_menu.h). Per session, because "show me every
    // tool result" is a property of the thread you are reading, not of the
    // app: a debugging thread wants them open and a long chat does not. An
    // absent id means the default (folded). Auto-persists.
    int get_tool_fold(const std::string& id) const;
    // Whether THIS thread ever chose a fold mode; get_tool_fold answers Fold
    // (0) either way, so the default-vs-chosen question needs this.
    bool has_tool_fold(const std::string& id) const;
    void set_tool_fold(const std::string& id, int mode);  // auto-persists

    // How far a thread had been READ, as the timestamp of its newest message
    // at the moment it was last open. Persisted so reopening a conversation
    // can say what arrived while you were away — without it, a thread that
    // gained twelve messages overnight looks exactly like one that gained
    // none. 0 means never opened (so nothing is marked new).
    // A plain store: it records whatever it is given. "Never go backwards" is
    // the transcript's rule, not this one's — it only advances the stamp when
    // the reader has actually reached the end — and keeping the policy at the
    // call site is what lets a test place the boundary anywhere it likes.
    int64_t get_last_read(std::string_view id) const;
    void set_last_read(const std::string& id, int64_t stamp);  // auto-persists
    int64_t get_read_seq(std::string_view id) const;
    void set_read_seq(const std::string& id, int64_t seq);
    std::uint64_t read_revision() const;

    // The read-stamp map is the ONE per-thread record this app writes without
    // being asked. Star, mute, archive and tool-fold are all a deliberate act
    // on one thread, so they grow with intent and are correctly unbounded.
    // Reaching the bottom of a thread is not an act -- it is what reading is
    // -- and it wrote an entry that nothing ever removed, in a file that is
    // fully re-serialised and rewritten on every single advance.
    //
    // MEASURED, with the app driven through 1500 frames opening threads
    // (HANABI_SOAK=1500 HANABI_STRESS=threads):
    //
    //   seeded entries   settings.json   RSS       frame time
    //             none         113 B     47.5 MB   4.17 ms
    //            2,000        72 KB      48.3 MB   4.24 ms
    //           10,000       360 KB      52.3 MB   4.64 ms
    //
    // Five megabytes of resident memory and half a millisecond a frame, from a
    // file, and both keep growing for as long as the app is used. So: keep the
    // most recently READ threads and drop the rest.
    //
    // What dropping one costs: the transcript only computes an unread divider
    // when the stamp is > 0, so a thread whose stamp was dropped opens with no
    // "new since you were last here" line. It does not open marked unread and
    // it does not lose anything else. Two thousand threads is far past any
    // catalog a person navigates by hand, and the entries dropped are the ones
    // read longest ago.
    static constexpr std::size_t kMaxLastRead = 2000;

    // Entries currently held (tests / instrumentation).
    std::size_t last_read_count() const;

    // ── Preference slots (settings modal). Each auto-persists (mirrors
    // set_theme) AND marks the sync-dirty flag. They persist locally FIRST --
    // the app is fully usable offline. The loader's `update_settings` push
    // (a camelCase JSON body) goes ONLY to the legacy HTTP backend's
    // configured `settings_update_path`; it is not a contract of the journal backend,
    // whose shared choices live in the synced preferences document
    // (api/synced_preferences.h) and move through its own driver, one
    // top-level key at a time. The slots below are not among them, which is
    // why their Settings rows say On this Mac. The launch
    // defaults (default model / effort) reach the journal backend through the create
    // command's own `options.llm` -- see AppComponent::request_kickoff.

    // Yap / verbosity level: 0 = No yapping, 1 = A little, 2 = Full. Default 2.
    int get_yap_level() const;
    void set_yap_level(int level);  // auto-persists + marks dirty

    // Auto-archive threads after N days. 0 = never. Default 5.
    int get_auto_archive_days() const;
    void set_auto_archive_days(int days);  // auto-persists + marks dirty

    // Notification sound on/off. Default true (Ping).
    bool get_notification_sound() const;
    void set_notification_sound(bool on);  // auto-persists + marks dirty
    bool is_turn_starred(const std::string& session_id, const std::string& message_id) const;
    void set_turn_starred(const std::string& session_id, const std::string& message_id, bool on);
    const std::vector<std::string>& starred_turns(const std::string& session_id) const;
    const std::string& get_session_theme(const std::string& id) const;
    void set_session_theme(const std::string& id, const std::string& choice);
    bool get_thread_colours() const;
    void set_thread_colours(bool on);
    int get_sound_override(const std::string& id) const;
    void set_sound_override(const std::string& id, int mode);
    bool sound_for(const std::string& id) const;
    std::optional<hanabi::session_sound::Tone> chime_for(const std::string& id) const;

    // ── Local display preferences. Persisted, but NOT part of the web
    // preferences schema and never marked dirty: how this machine draws the
    // transcript is not something another device wants pushed onto it.

    // Show the time on transcript rows. Default true (the long-standing
    // behaviour).
    // How wide a message may get before it wraps: "comfortable" (768 column,
    // the default), "wide" (1024) or "full" (the whole pane). The transcript
    // and the composer follow the same column. The reference's
    // TranscriptWidth. Auto-persists.
    const std::string& get_transcript_width() const;
    void set_transcript_width(const std::string& choice);

    bool get_show_timestamps() const;
    void set_show_timestamps(bool on);  // auto-persists

    // The marks a sidebar thread row may draw, one choice each. All on by
    // default, which is the row as it has always read. Last updated used to
    // ride show_timestamps, so a file written before the split gives the new
    // key that key's answer rather than putting ages back on a list whose
    // reader had turned times off. This Mac only; auto-persist.
    bool get_mark_status() const;
    void set_mark_status(bool on);
    bool get_mark_pin() const;
    void set_mark_pin(bool on);
    bool get_mark_muted_bell() const;
    void set_mark_muted_bell(bool on);
    bool get_mark_archive() const;
    void set_mark_archive(bool on);
    bool get_mark_last_updated() const;
    void set_mark_last_updated(bool on);
    bool get_mark_subagent_total() const;
    void set_mark_subagent_total(bool on);
    bool get_mark_working_subagents() const;
    void set_mark_working_subagents(bool on);

    // Agent replies without bubbles. Off fresh, the way the reference has
    // it; on, a reply takes the whole column as bare text.
    bool get_bare_replies() const;
    void set_bare_replies(bool on);

    // Chat · Find: Cmd+F lands on the NEWEST match of a fresh search, and
    // Cmd+G walks toward older ones (the reference's "Start from the newest
    // match", the reference's 0.8.4). Default off. Auto-persists.
    bool get_find_newest_first() const;
    void set_find_newest_first(bool on);

    // Chat · Thread names: whether a create the person did not name leaves
    // the naming to the server (Issues iss-xxxx; the reference's "Name new
    // threads automatically", default on). On, an unnamed create sends no
    // title and the server names the thread; off, the first line of the
    // prompt is stamped. A typed name or a rename always wins. This Mac
    // only. Auto-persists.
    bool get_auto_name_threads() const;
    void set_auto_name_threads(bool on);

    // The order inside every sidebar section (the reference's Sort by,
    // the reference's 0.8.9): "activity" = recent activity, the order the list
    // always had; "oldest" = oldest CREATED first; "newest" = newest CREATED
    // first; unknown creation times last in both. Auto-persists.
    const std::string& get_sort_order() const;
    void set_sort_order(const std::string& order);
    bool sort_uses_created_at() const;

    // The Artifacts pane's scope, sort and kind chips, as
    // ui/artifact_library.h spells them. The search text deliberately
    // doesn't persist: a pane that reopens filtered by last week's words
    // reads as a library that lost everything. Auto-persist.
    const std::string& get_artifacts_scope() const;
    void set_artifacts_scope(const std::string& scope);
    const std::string& get_artifacts_sort() const;
    void set_artifacts_sort(const std::string& sort);
    const std::string& get_artifacts_kinds() const;
    void set_artifacts_kinds(const std::string& kinds);

    // Which version of the one-shot carry of this Mac's pins to the web's
    // pin column has COMPLETED here (iss-xxxx; the reference's
    // pinsMigratedToOverlayVersion). Written only when every pin landed.
    int get_pins_migrated_version() const;
    void set_pins_migrated_version(int v);
    // The compaction boundary the person set on the web, as last read
    // (0 = never set / Auto). A new thread asks for it.
    int get_account_autocompact() const;
    void set_account_autocompact(int pct);

    // Screenshot to composer (Ctrl+Shift+4; Issues iss-xxxx). Off by default:
    // the one chord held while the app is in the background.
    bool get_capture_hotkey_enabled() const;
    void set_capture_hotkey_enabled(bool on);
    // "Include app text": the capture also stages the window's accessibility
    // text as a text file (ui/screen_capture.h). Off by default, separately:
    // it needs the Accessibility grant the pixels don't, and field contents
    // are a bigger thing to send than a picture of them.
    bool get_capture_app_text() const;
    void set_capture_app_text(bool on);

    // Open diff links in the app's Companion rather than the browser. A
    // stored choice wins either way; a reader who never chose gets the
    // split pane, because gating diffs sent every default reader's diff
    // to the web (the reference's later ruling, and the reason the choice
    // is optional rather than a bool with a default baked in).
    std::optional<bool> get_native_diffs_choice() const;
    void set_native_diffs(bool on);
    // "Open items in": "split" (default), "overlay" or "browser". And the
    // Companions themselves, one record per conversation, as the JSON
    // ecs/companion_container.h writes -- Settings owns only the bytes.
    // Whether a task may open in the Companion at all, the same exception
    // a stored diffs-off already is. Off sends tasks to the browser; on
    // doesn't overrule "open items in: browser", which stays a real
    // destination for everything. Default on.
    bool get_tasks_in_companion() const;
    void set_tasks_in_companion(bool on);  // auto-persists
    const std::string& get_open_items_in() const;
    void set_open_items_in(std::string where);
    const std::string& get_companions_json() const;
    void set_companions_json(std::string json);

    // Plugin stores this reader added in Settings, as canonical base URLs,
    // and the two documents the plugin host owns: installed plugins with
    // their consent and placements, and each plugin's private storage.
    // Settings owns only the bytes, the way it does for Companions; the
    // host revalidates both documents on the way in.
    const std::vector<std::string>& get_store_urls() const;
    void set_store_urls(std::vector<std::string> urls);
    const std::string& get_plugin_installs_json() const;
    void set_plugin_installs_json(std::string json);
    const std::string& get_plugin_storage_json() const;
    void set_plugin_storage_json(std::string json);

    // How the sidebar sections threads (the reference's Group by): "space"
    // (the default: the server Space, else workspace folder), "folder",
    // "status" (Pinned / Recents only) or "flat". And "only ungrouped",
    // which keeps just the threads in no section. Auto-persist.
    // The icon set the status marks are drawn in: "normal" (default) or
    // "faces" (the Faces character's faces, ui/faces.h). Auto-persists.
    std::string get_icon_set() const;
    void set_icon_set(const std::string& s);
    std::string get_session_grouping() const;
    void set_session_grouping(const std::string& g);
    bool get_only_ungrouped() const;
    void set_only_ungrouped(bool on);

    // A saved New Chat setup: every staged launch choice, by name. The
    // Options chip saves and reapplies these; a folder or Space that no
    // longer exists simply doesn't stage when one is applied.
    struct LaunchSetup {
        std::string name, model, effort, harness, selection, space, folder;
        std::vector<std::string> nodes;
        bool fast = false;
        int sensitive = 0;  // 0 standard, 1 ask, 2 born
        bool operator==(const LaunchSetup&) const = default;
    };
    const std::vector<LaunchSetup>& get_launch_setups() const;
    void add_launch_setup(LaunchSetup setup);
    void remove_launch_setup(std::string_view name);

    // Saved templates for the composer's / menu (ui/composer_templates.h).
    // add_template answers why it refused, or "" when it saved; both
    // auto-persist. `builtins` is the menu's own verbs, which no template
    // may take.
    const std::vector<hanabi::templates::Template>& get_templates() const;
    std::string add_template(std::string_view rawName, std::string_view text,
                             const std::vector<std::string_view>& builtins);
    void remove_template(std::string_view name);
    // Slash usage for ranking: name -> {score, updated unix}. Capped at
    // 100 entries, decayed where it's read (ui/slash_rank.h).
    struct SlashUsage { double score = 0.0; std::int64_t updated = 0; };
    const std::map<std::string, SlashUsage>& get_slash_usage() const;
    void note_slash_use(const std::string& name, std::int64_t now, double decayed_score);

    // Appearance · Context: the context meter's caption carries the full
    // accounting (lifetime totals, cache split, last call, last compaction,
    // sub-agent rollup) when on; off, how full the window is. Default off.
    bool get_context_detail() const;
    void set_context_detail(bool on);  // auto-persists

    // Appearance · Composer: whether a conversation with no fold choice of
    // its own starts with its tool rows OPEN (the reference's "Tool, thinking
    // and delivery chips"). A per-thread choice (set_tool_fold) always wins.
    bool get_disclosure_chips_open() const;
    void set_disclosure_chips_open(bool on);  // auto-persists

    // Composer chips, one choice for each chip the strip really draws in a
    // conversation. Every one starts on, which is the strip a reader has
    // today. Hiding a chip only takes it out of the strip's pricing and
    // drawing; the model, node, plan and other state behind it stays as it
    // was, so showing the chip again doesn't invent a fresh choice.
    bool get_chip_subagents() const;
    void set_chip_subagents(bool on);  // auto-persists
    bool get_chip_nodes() const;
    void set_chip_nodes(bool on);  // auto-persists
    bool get_chip_model() const;
    void set_chip_model(bool on);  // auto-persists
    bool get_chip_context() const;
    void set_chip_context(bool on);  // auto-persists
    bool get_chip_skills() const;
    void set_chip_skills(bool on);  // auto-persists
    bool get_chip_changes() const;
    void set_chip_changes(bool on);  // auto-persists
    bool get_chip_plan() const;
    void set_chip_plan(bool on);  // auto-persists

    // Rows open by default. Tools keep disclosure_chips_open above, whose
    // per-conversation mode has an Auto answer these two don't share.
    // Thinking and deliveries each start folded, as they do today; a row
    // the reader opens or closes in a conversation wins over its default.
    bool get_thinking_open_by_default() const;
    void set_thinking_open_by_default(bool on);  // auto-persists
    bool get_deliveries_open_by_default() const;
    void set_deliveries_open_by_default(bool on);  // auto-persists

    // Rotate the theme automatically every N seconds; 0 (the default) is off.
    // ONE number rather than an enabled flag plus an interval, so "off" can
    // never disagree with "every 15 minutes". Seconds, though the sheet only
    // offers minute presets: the presets can change without migrating anyone's
    // settings, and a test can rotate in a second.
    int get_theme_rotate_secs() const;
    void set_theme_rotate_secs(int secs);  // auto-persists
    // List sub-agents that have FINISHED in the transcript's sub-agent rollup.
    // Global (not per session or per thread) and off by default: a finished
    // sub-agent has nothing left to say, and on a thread that spawned dozens it
    // is the finished ones that bury the two still working. The rollup's
    // headline still counts every sub-agent whatever this says, so turning it
    // off hides chips, never the fact that the work happened. Auto-persists.
    bool get_show_finished_subagents() const;
    void set_show_finished_subagents(bool on);  // auto-persists
    bool get_subagent_sidebar_open() const;
    void set_subagent_sidebar_open(bool on);
    // The day row above the first message of each new local calendar day.
    // Default true. A reader who works one thread all day sees a divider that
    // never tells them anything, so it is theirs to turn off.
    bool get_show_date_dividers() const;
    void set_show_date_dividers(bool on);  // auto-persists

    // Render the model's reasoning blocks (the folded "Thought for a moment"
    // rows) at all. Default true. Off drops them from the transcript
    // entirely — reasoning is not the answer, and some readers want only the
    // answer.
    bool get_show_reasoning() const;
    void set_show_reasoning(bool on);  // auto-persists

    // Fold a very long message behind a "Show more" button. Default true.
    // Off renders every message at full length: slower on a huge paste, but
    // it is the reader's call whether the transcript may hide text from them.
    bool get_fold_long_messages() const;
    void set_fold_long_messages(bool on);  // auto-persists
    bool get_compress_runs() const;
    void set_compress_runs(bool on);

    // How much of a transcript this device draws (ui/transcript_display.h).
    // All of these stay on this Mac: how quiet a transcript should be is a
    // fact about the screen it's read on, and there's no project model to
    // hang a narrower streaming choice on yet.
    const std::string& get_tool_calls_in_chat() const;
    void set_tool_calls_in_chat(const std::string& mode);
    const std::string& get_response_streaming() const;
    void set_response_streaming(const std::string& mode);
    bool get_fold_background_updates() const;
    void set_fold_background_updates(bool on);
    bool get_render_math() const;
    void set_render_math(bool on);
    bool get_open_at_last_message() const;
    void set_open_at_last_message(bool on);

    // Memory backend: "traditional" (default) or "hindsight".
    const std::string& get_memory_backend() const;
    void set_memory_backend(
        const std::string& backend);  // auto-persists + dirty

    // Default model id, e.g. "default" (server default) / a named model.
    const std::string& get_default_model() const;
    void set_default_model(const std::string& model);  // auto-persists + dirty

    // Effort level for new work: one of the server's own tokens (low, medium,
    // high, xhigh, max — src/ui/effort_menu.h). Local-only: it is NOT in the
    // backend preference payload, because hanabi has no confirmed field for
    // it. Persists across restarts like every other preference here.
    const std::string& get_default_effort() const;
    void set_default_effort(const std::string& effort);  // auto-persists

    // Which keystroke in the composer sends: hanabi::kSendKeyReturn (plain
    // Return, the default every chat app trains people to expect) or
    // hanabi::kSendKeyCmdReturn (Cmd+Return, for people who want Return free).
    // Local-only, like the effort token: the backend preference payload has no
    // field for it. See hanabi::enter_sends for what the choice MEANS.
    const std::string& get_send_key() const;
    void set_send_key(const std::string& key);  // auto-persists

    hanabi::shortcuts::Shortcut get_shortcut(
        hanabi::shortcuts::Command command) const;
    hanabi::shortcuts::Bindings get_shortcuts() const;
    hanabi::shortcuts::Validation set_shortcut(
        hanabi::shortcuts::Command command,
        hanabi::shortcuts::Shortcut shortcut);
    void reset_shortcuts();
    void clear_shortcut(hanabi::shortcuts::Command command);
    bool get_shortcut_enabled(hanabi::shortcuts::Command command) const;
    void set_shortcut_enabled(hanabi::shortcuts::Command command, bool on);
    bool shortcuts_are_default() const;
    hanabi::shortcuts::Shortcut get_global_shortcut(
        hanabi::globals::Slot slot) const;
    void set_global_shortcut(hanabi::globals::Slot slot,
                             hanabi::shortcuts::Shortcut shortcut);
    bool get_global_enabled(hanabi::globals::Slot slot) const;
    void set_global_enabled(hanabi::globals::Slot slot, bool on);
    hanabi::globals::Requests get_global_requests() const;
    std::uint64_t shortcut_revision() const;
    // The reader's contextual rules that survived loading, and one
    // warning for each that didn't (keybindings.h). The file's own
    // spelling is what gets saved back, bad entries included: a rule
    // the app couldn't read is still the reader's to fix.
    const std::vector<hanabi::keybindings::Rule>& keybinding_rules() const;
    const std::vector<std::string>& keybinding_warnings() const;
    std::uint64_t font_revision() const;

    // ── Backend-sync bookkeeping. Any preference change flips settings_dirty_;
    // the loader debounces + pushes to the backend (best-effort) via
    // ApiClient::update_settings, then clears the flag. Purely in-memory (NOT
    // persisted): a relaunch starts clean and a real change re-flips it.
    bool is_settings_dirty() const;
    void mark_settings_dirty();
    void clear_settings_dirty();

    std::string get_settings_path() const;

    // The settings chassis (ui/settings_keys.h). A key this build can't
    // read drops only itself: the rest of the file loads, the dropped key
    // keeps its default or whatever was already in memory, and Settings
    // names it here. No sentence repeats a value -- a settings file can
    // hold a path or a pattern somebody wouldn't paste into a bug report.
    // A key this build doesn't know at all is another build's work, so it
    // rides through every save verbatim rather than being erased by the
    // first launch of an older copy.
    struct DroppedKey {
        std::string key;
        std::string problem;  // "needs a number", "needs a list", ...
    };
    const std::vector<DroppedKey>& dropped_keys() const;
    const std::vector<std::string>& unknown_keys() const;
    // The file itself wouldn't parse, or wasn't an object. Nothing in it
    // was applied, because half a file is worse than a named refusal.
    const std::string& settings_load_problem() const;

    // One row against its defaults. `row_changed` compares the keys the
    // registry says the row owns with a fresh store's, cached on the
    // change revision so a frame of Settings doesn't reserialise the file.
    // Reset puts those keys back and drops the row's per-thread overrides;
    // every other key in the file, neighbours included, keeps its value
    // because the work happens on the whole serialised file and only the
    // row's paths move. Applying to all threads keeps the row's value and
    // clears just the overrides -- the only scope this client has.
    bool row_changed(std::string_view row) const;
    int row_override_count(std::string_view row) const;
    bool reset_row(std::string_view row);
    bool apply_row_to_all_threads(std::string_view row);

    bool auto_save_enabled = true;

   private:
    int window_width_ = 1100;
    int window_height_ = 760;
    std::string last_session_;
    std::vector<std::string> open_tabs_;
    std::vector<std::string> pinned_tabs_;
    std::string tab_layout_;
    bool station_layout_ = false;
    std::string workspaces_json_;
    std::string active_tab_;
    std::string theme_ = "dark";
    bool split_open_ = false;
    float split_ratio_ = 0.5f;
    int split_focused_pane_ = 0;
    std::string split_panes_[2];
    std::string font_choice_ = "default";
    // The Emphasis preference is the face emphasized text draws in; "regular"
    // is emphasis OFF. The reference's emphasis is its SemiBold face, so a
    // reader who never chose gets that. A "regular" stored before the
    // visual migration can't tell a choice from the old default, because
    // every save wrote every key, so the migration moves it once.
    std::string font_weight_ = "semibold";
    std::string user_font_;
    std::string assistant_font_;
    std::string user_font_weight_ = "regular";
    std::string assistant_font_weight_ = "regular";
    std::string code_font_;
    int code_font_size_ = 0;
    double user_text_scale_ = 1.0;
    double assistant_text_scale_ = 1.0;
    std::string accent_choice_ = "default";
    std::string background_ = "smoke";
    std::string background_dim_ = "balanced";
    std::string background_color_ = "midnight";
    std::string background_photo_;
    std::string highlight_choice_ = "default";
    std::string settings_pane_ = "general";
    std::string backend_endpoint_;
    std::string web_panel_;
    bool restore_tabs_ = true;
    bool seen_welcome_ = false;
    bool preview_tabs_ = true;
    bool confirm_quit_ = true;
    bool escape_stops_ = false;
    bool inbox_triage_ = false;
    bool send_chords_ = false;
    std::string apply_mode_ = "after_tool_round";
    std::map<std::string, bool> experiments_;
    bool changed_file_rows_ = true;
    bool diff_cards_ = true;
    std::string diff_layout_ = "stacked";
    std::string diff_colors_ = "red_green";
    bool diff_hide_whitespace_ = true;
    std::map<std::string, std::string> triage_bindings_;
    std::map<std::string, bool> triage_enabled_;
    double text_scale_ = 1.0;
    int line_spacing_ = 100;
    bool pane_focus_ring_ = true;
    bool double_click_tab_handle_zoom_ = false;
    std::string pane_zoom_path_;
    int pane_ring_strength_ = hanabi::kPaneRingStrengthDefaultPercent;
    bool load_earlier_automatically_ = true;
    bool pin_prompt_at_top_ = false;
    bool broadcast_mode_ = false;
    bool jump_to_latest_ = true;
    bool show_minimap_ = true;
    std::string minimap_hidden_marks_;
    bool notifications_enabled_ = true;
    bool run_chime_ = false;
    bool notify_subagents_ = true;
    // A fresh install does not interrupt. The web starts its session kinds
    // off, and Hanabi starting them on meant a new reader's first afternoon
    // was banners nobody asked for. An install that already existed keeps
    // them: load_save_file turns them back on when a settings file predates
    // the keys, so this default only reaches people who never had one.
    bool notify_finished_ = false;
    bool notify_blocked_ = false;
    bool notify_waiting_ = false;
    bool notify_updates_ = false;
    bool kinds_on_by_default_ = false;  // a settings file existed at load
    std::optional<hanabi::notification_prefs::Prefs> before_quiet_;
    bool spoken_alerts_ = false;
    bool spoken_blocked_ = true;
    bool spoken_waiting_ = true;
    bool spoken_finished_ = true;
    bool run_music_ = false;
    bool dock_badge_ = true;
    bool menu_bar_counts_ = false;  // the preview's row, off
    std::set<std::string> finish_watches_;
    hanabi::notification_prefs::Prefs notification_prefs() const;
    void store_notification_prefs(const hanabi::notification_prefs::Prefs& p);
    void forget_quiet_snapshot() { before_quiet_.reset(); }
    bool spotlight_indexing_ = true;
    bool send_usage_data_ = true;
    std::string export_dir_;  // empty = the built-in default
    bool sidebar_collapsed_ = false;
    // 0 == unlimited; default 1 GiB. See get/set_cache_cap_bytes.
    std::uint64_t cache_cap_bytes_ = 1024ull * 1024 * 1024;
    int transcript_cache_threads_ = hanabi::transcript_cache_limits::kDefaultThreads;
    int transcript_cache_messages_ =
        hanabi::transcript_cache_limits::kDefaultMessages;
    std::uint64_t message_index_bytes_ =
        hanabi::message_index_limits::kDefaultBytes;
    std::vector<std::string> starred_ids_;
    std::map<std::string, bool> archived_;
    std::vector<std::string> muted_ids_;
    std::map<std::string, hanabi::settlement::Record> thread_settlement_;
    bool auto_settle_idle_ = false;
    int auto_settle_days_ = hanabi::settlement::kDefaultIdleDays;
    std::uint64_t settlement_revision_ = 0;
    mutable hanabi::settlement::Inputs settlement_cache_;
    mutable std::uint64_t settlement_cache_revision_ = ~std::uint64_t{0};
    // Membership indexes over the two vectors above. The vectors stay the
    // source of truth because they carry ORDER and are what round-trips
    // through JSON; these only answer is_starred / is_muted, which
    // apply_local_overlays asks once per session on every list fetch --
    // O(sessions x starred) with a linear scan. Rebuilt wholesale in
    // load_save_file and maintained by set_starred / set_muted; nothing else
    // may touch the vectors without touching these.
    std::unordered_set<std::string> starred_set_;
    std::unordered_set<std::string> muted_set_;
    std::map<std::string, std::vector<std::string>> row_order_;
    std::vector<std::string> collapsed_shelves_;
    std::vector<std::string> acknowledged_blocked_;
    std::vector<std::string> expanded_parents_;
    std::string selected_view_;
    std::string sidebar_panel_ = "home";
    std::vector<std::string> collapsed_sections_;
    bool show_hidden_sessions_ = false;
    std::string hide_sessions_matching_ = "^hide-this-session-";
    bool needs_you_first_ = false;
    bool search_content_ = true;
    bool search_include_subagents_ = false;
    bool search_include_settings_ = false;
    bool search_include_archived_ = false;  // fresh; a file without it reads on
    bool search_panel_live_ = false;
    hanabi::views::Store saved_views_;
    std::optional<std::string> saved_views_unreadable_;
    std::map<std::string, int64_t, std::less<>> last_read_;
    std::map<std::string, int64_t, std::less<>> read_seq_;
    // Drop the oldest stamps down to kMaxLastRead. Called after an insert and
    // after a load, so a file written by an older build shrinks on first run.
    void prune_last_read();
    std::map<std::string, int> tool_fold_;
    std::map<std::string, int> sound_override_;
    std::map<std::string, std::string> session_theme_;
    // The last appearance value seen from outside this store, per key.
    // Bookkeeping for apply_appearance_file, not a preference anybody sets.
    std::map<std::string, std::string> appearance_file_applied_;
    bool thread_colours_ = true;
    std::map<std::string, std::vector<std::string>> starred_turns_;
    // Preference slots (see getters). Defaults mirror the web defaults.
    int yap_level_ = 2;
    int auto_archive_days_ = 5;
    bool notification_sound_ = true;
    bool show_timestamps_ = true;
    bool mark_status_ = true;
    bool mark_pin_ = true;
    bool mark_muted_bell_ = true;
    bool mark_archive_ = true;
    bool mark_last_updated_ = true;
    bool mark_subagent_total_ = true;
    bool mark_working_subagents_ = true;
    bool bare_replies_ = false;
    bool find_newest_first_ = false;
    bool auto_name_threads_ = true;
    std::string sort_order_ = "activity";
    std::string artifacts_scope_ = "open";
    std::string artifacts_sort_ = "newest";
    std::string artifacts_kinds_;
    int pins_migrated_version_ = 0;
    // One-time move to the current look (settings.cpp). A fresh object is
    // already there; only a file written before the marker reads 0.
    int visual_migration_ = 1;
    int account_autocompact_ = 0;
    bool capture_hotkey_enabled_ = false;
    bool capture_app_text_ = false;
    bool native_diffs_ = false;
    bool native_diffs_chosen_ = false;
    bool tasks_in_companion_ = true;
    std::string open_items_in_ = "split";
    std::string companions_json_;
    std::vector<std::string> store_urls_;
    std::string plugin_installs_json_;
    std::string plugin_storage_json_;
    std::string session_grouping_ = "status";  // fresh; an existing file without the key reads "space"
    std::string icon_set_ = "normal";
    bool only_ungrouped_ = false;
    std::vector<hanabi::templates::Template> templates_;
    std::vector<LaunchSetup> launch_setups_;
    std::map<std::string, SlashUsage> slash_usage_;
    bool context_detail_ = false;
    bool disclosure_chips_open_ = false;
    bool chip_subagents_ = true;
    bool chip_nodes_ = true;
    bool chip_model_ = true;
    bool chip_context_ = true;
    bool chip_skills_ = true;
    bool chip_changes_ = true;
    bool chip_plan_ = true;
    bool thinking_open_by_default_ = false;
    bool deliveries_open_by_default_ = false;
    std::string transcript_width_ = "fit";
    bool transcript_width_chosen_ = false;  // only a chosen width is saved
    int theme_rotate_secs_ = 0;
    bool show_finished_subagents_ = false;
    bool subagent_sidebar_open_ = false;
    bool show_date_dividers_ = true;
    bool show_reasoning_ = true;
    bool fold_long_messages_ = false;  // the reference shows a long reply whole
    bool compress_runs_ = true;
    std::string tool_calls_in_chat_ = "show_all";
    std::string response_streaming_ = "live";
    bool fold_background_updates_ = false;
    bool render_math_ = true;  // what Hanabi has always drawn
    bool open_at_last_message_ = false;
    int quiet_start_minutes_ = 0;
    int quiet_end_minutes_ = 0;
    std::string memory_backend_ = "traditional";
    std::string default_model_ = "default";
    std::string default_effort_ = "high";
    std::string send_key_ = "return";
    std::array<std::optional<hanabi::shortcuts::Shortcut>,
               hanabi::shortcuts::kDefinitions.size()>
        custom_shortcuts_{};
    std::array<bool, hanabi::shortcuts::kDefinitions.size()>
        shortcut_off_{};
    std::array<std::optional<hanabi::shortcuts::Shortcut>,
               hanabi::globals::kSlotCount>
        custom_globals_{};
    std::array<bool, hanabi::globals::kSlotCount> global_off_{};
    std::string quit_mode_;
    std::string keybindings_json_;
    std::vector<hanabi::keybindings::Rule> keybinding_rules_;
    std::vector<std::string> keybinding_warnings_;
    std::uint64_t shortcut_revision_ = 0;
    std::uint64_t read_revision_ = 0;
    std::uint64_t font_revision_ = 0;
    // In-memory only: set on any preference change, cleared by the loader
    // after a successful (or best-effort) backend push.
    bool settings_dirty_ = false;

    void request_save();
    bool write_save_file_now(std::chrono::steady_clock::time_point now);
    bool load_save_file_from_disk();
    // The file as a tree, and a tree folded back in. The write path spells
    // the big per-thread maps straight to bytes, so it asks for the tree
    // without them; reset asks for the whole file, because reloading a
    // partial tree would clear every map the tree left out.
    nlohmann::json serialize_settings(bool include_big_maps) const;
    void apply_settings_json(const nlohmann::json& j);
    void clear_row_overrides(std::string_view row);
    // Bumped by every setter that asks for a save, and by a load. The
    // changed-rows cache below is the reader, and it only runs while
    // Settings is drawing, over the preferences alone.
    std::uint64_t change_revision_ = 0;
    mutable std::uint64_t changed_cache_revision_ = ~std::uint64_t{0};
    mutable std::set<std::string> changed_rows_;
    std::vector<DroppedKey> dropped_keys_;
    std::vector<std::string> unknown_keys_;
    std::string unknown_keys_json_;  // an object, verbatim, or empty
    std::string load_problem_;
    bool save_pending_ = false;
    bool save_failed_ = false;
    std::chrono::steady_clock::time_point save_first_pending_at_{};
    std::chrono::steady_clock::time_point save_due_at_{};
    std::uint64_t save_writes_ = 0;
};
