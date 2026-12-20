#pragma once

// The Settings registry: every pane, every row a pane draws, and every gap
// a pane admits to (parity ST-01).
//
// Three claims stay separate here because conflating them is how the
// reference lost eighteen rows without anyone noticing. A pane exists in
// the registry whether or not it is listed; a row is a control or readout
// a pane actually draws; a gap is a setting Hanabi does not have, named
// outside the form rather than drawn as a disabled row. Search covers all
// three, so typing "server" answers the question the origin marks exist
// for, and typing "speech" says plainly that there is nothing to switch on.
//
// Slugs are stable ids, not labels. They are persisted and they are deep
// links, so a pane that changed its name keeps the slug it had -- Keyboard
// is still "shortcuts", Chat Behavior still "chat" -- and the names a
// reader might arrive with land through kAliases instead of 404ing into
// General.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace hanabi::settings_catalog {

enum class Pane {
    General,
    Appearance,
    Composer,
    Chat,  // labelled Chat Behavior; the slug predates the label
    Sidebar,
    CustomViews,
    Search,
    Storage,  // Storage & Memory
    Notifications,
    Permissions,
    BugReporting,
    Companion,
    Slack,
    Connection,
    Model,  // Harness & Model
    Memory,  // Agent Memory
    Birdwatch,
    Shortcuts,  // Keyboard
    Speech,
    Commands,  // Slash Commands
    Skills,
    Labs,
    Debug,
    AutoApprove,
    LeavingSoon,
    About,
    Changelog,
    Sync,
};

enum class Group { App, Backend, Input, Extend, Hanabi };

struct PaneInfo {
    Pane pane;
    Group group;
    const char* label;
    const char* slug;
    const char* summary;
    const char* icon;
    // Whether the pane list offers it. A pane whose feature does not exist
    // is registered and unlisted rather than listed and empty: a row in the
    // list promises a page, and the gap entry on a listed pane is where a
    // reader learns the thing is missing. Birdwatch follows the reference
    // exactly -- it appears only while its Labs switch is on, and no switch
    // exists here because no feature does.
    bool listed = true;
};

inline constexpr std::array<PaneInfo, 28> kPanes{{
    {Pane::General, Group::App, "General", "general",
     "Unattended work, and what comes back on restart", "gear"},
    {Pane::Appearance, Group::App, "Appearance", "appearance",
     "Theme, typeface, and the colours you can name", "paintbrush"},
    {Pane::Composer, Group::App, "Composer", "composer",
     "How a message sends, and what the strip shows", "list_plus"},
    {Pane::Chat, Group::App, "Chat Behavior", "chat",
     "What a transcript shows you, and how much of it", "chat_bubbles"},
    {Pane::Sidebar, Group::App, "Sidebar", "sidebar",
     "How the list groups, sorts and colours threads", "panel_left"},
    {Pane::CustomViews, Group::App, "Custom Views", "custom-views",
     "The views you saved, and the originals", "folder_grid"},
    {Pane::Search, Group::App, "Search", "search",
     "Finding a match, and what search can reach", "search"},
    {Pane::Storage, Group::App, "Storage & Memory", "storage",
     "What is kept on this disk and in memory", "drive"},
    {Pane::Notifications, Group::App, "Notifications", "notifications",
     "When this Mac may interrupt you, and when it may not", "bell"},
    {Pane::Permissions, Group::App, "Permissions", "permissions",
     "What macOS has allowed, and what leaves this Mac", "check_circle"},
    {Pane::BugReporting, Group::App, "Bug Reporting", "bug-reporting",
     "Reporting what you are looking at", "blocked"},
    {Pane::Companion, Group::App, "Companion Mode", "companion",
     "Where diffs and changed files open", "layers"},
    {Pane::Slack, Group::App, "Slack", "slack",
     "Chat rooms, reactions and sounds", "chat_bubbles", false},
    {Pane::Connection, Group::Backend, "Backend", "connection",
     "Which backend this window talks to, and who it thinks you are", "network"},
    {Pane::Model, Group::Backend, "Harness & Model", "model",
     "What a new conversation starts on", "cpu"},
    {Pane::Memory, Group::Backend, "Agent Memory", "memory",
     "What the agent remembers about you, as files you can read and edit", "layers"},
    {Pane::Birdwatch, Group::Backend, "Birdwatch", "birdwatch",
     "Your Birdwatch namespace", "home", false},
    {Pane::Shortcuts, Group::Input, "Keyboard", "shortcuts",
     "Chords you can rebind, and the ones the system owns", "keyboard"},
    {Pane::Speech, Group::Input, "Speech", "speech",
     "Push to talk, dictation and reading aloud", "chat_bubbles", false},
    {Pane::Commands, Group::Input, "Slash Commands", "commands",
     "What a slash in the composer can do here", "list_plus"},
    {Pane::Skills, Group::Extend, "Skills", "skills",
     "Personal and Space skills", "skills", false},
    {Pane::Labs, Group::Extend, "Experiment Labs", "labs",
     "Switches for work that is still risky", "sliders"},
    {Pane::Debug, Group::Extend, "Debug", "debug",
     "This build, and what its gates say", "sliders"},
    {Pane::AutoApprove, Group::Extend, "Auto-Approve", "auto-approve",
     "Approvals you own, and their log", "checklist", false},
    {Pane::LeavingSoon, Group::Extend, "Leaving soon", "leaving-soon",
     "Features on their way out", "clock", false},
    {Pane::About, Group::Hanabi, "About", "about",
     "Version, and what this build carries", "info"},
    {Pane::Changelog, Group::Hanabi, "Changelog", "changelog",
     "What changed in each version", "list_plus", false},
    {Pane::Sync, Group::Hanabi, "Sync Import/Export", "sync",
     "Your settings as a file, and bringing one back", "drive"},
}};

inline constexpr size_t kPaneCount = kPanes.size();

inline constexpr size_t listed_count() {
    size_t n = 0;
    for (const PaneInfo& m : kPanes)
        if (m.listed) ++n;
    return n;
}

// Names a deep link, a palette row or an older settings file might carry,
// each landing on the pane that replaced it. The reference keeps the same
// kind of table for the same reason: a removed pane should land somewhere
// true, not silently on General.
struct Alias {
    const char* slug;
    Pane pane;
};
inline constexpr std::array<Alias, 17> kAliases{{
    {"chat-behavior", Pane::Chat},
    {"ai-chats", Pane::Chat},
    {"storage-memory", Pane::Storage},
    {"harness-model", Pane::Model},
    {"harness", Pane::Model},
    {"agent-memory", Pane::Memory},
    {"keyboard", Pane::Shortcuts},
    {"slash-commands", Pane::Commands},
    {"custom_views", Pane::CustomViews},
    {"companion-mode", Pane::Companion},
    {"experiments", Pane::Labs},
    {"experiment-labs", Pane::Labs},
    {"sync-import-export", Pane::Sync},
    {"import-export", Pane::Sync},
    {"data", Pane::Storage},
    {"account", Pane::Connection},
    {"backend", Pane::Connection},
}};

inline constexpr const char* group_heading(Group g) {
    switch (g) {
        case Group::App: return "APP";
        case Group::Backend: return "BACKEND";
        case Group::Input: return "INPUT";
        case Group::Extend: return "EXTEND";
        case Group::Hanabi: return "HANABI";
    }
    return "APP";
}

inline const PaneInfo& pane_info(Pane p) {
    for (const PaneInfo& m : kPanes)
        if (m.pane == p) return m;
    return kPanes[0];
}

// Nav indices count listed panes only, because they index what the reader
// can see and step through.
inline int pane_index(Pane p) {
    int at = 0;
    for (const PaneInfo& m : kPanes) {
        if (!m.listed) continue;
        if (m.pane == p) return at;
        ++at;
    }
    return 0;
}

inline Pane pane_at(int index) {
    if (index < 0) index = 0;
    Pane last = Pane::General;
    int at = 0;
    for (const PaneInfo& m : kPanes) {
        if (!m.listed) continue;
        last = m.pane;
        if (at == index) return m.pane;
        ++at;
    }
    return last;
}

inline Pane pane_from_slug(std::string_view slug) {
    for (const PaneInfo& m : kPanes)
        if (slug == m.slug) return m.listed ? m.pane : Pane::General;
    for (const Alias& a : kAliases)
        if (slug == a.slug) return pane_info(a.pane).listed ? a.pane : Pane::General;
    return Pane::General;
}

inline bool is_known_slug(std::string_view slug) {
    for (const PaneInfo& m : kPanes)
        if (slug == m.slug) return m.listed;
    for (const Alias& a : kAliases)
        if (slug == a.slug) return pane_info(a.pane).listed;
    return false;
}

// Where a choice lives. Four marks, and the distinction between the last
// two and Account is the one readers actually need: a model pick is chosen
// here and stamped on a create, so it does not follow anyone to another
// Mac, while memory files were never this Mac's to set.
enum class Origin { Device, Account, Sent, FromServer };
inline constexpr int kOriginCount = 4;

inline constexpr const char* origin_mark(Origin o) {
    switch (o) {
        case Origin::Device: return "On this Mac";
        case Origin::Account: return "On your MM3 account";
        case Origin::Sent: return "Sent to the server";
        case Origin::FromServer: return "From the server";
    }
    return "On this Mac";
}

inline constexpr const char* origin_short(Origin o) { return origin_mark(o); }

inline constexpr const char* origin_help(Origin o) {
    switch (o) {
        case Origin::Device: return "kept here only";
        case Origin::Account: return "follows your account";
        case Origin::Sent: return "chosen here, sent when it is used";
        case Origin::FromServer: return "the server's, shown here";
    }
    return "";
}

struct Row {
    const char* id;
    Pane pane;
    const char* title;
    const char* keywords;
    Origin origin;
    // The card the row sits in. Every pane draws one card per section with
    // the section's title outside and above it, the way the reference's
    // grouped form does, so a row without a section would be a row without
    // a home.
    const char* section = "";
    // Shown, not settable. Kept apart from Origin because a readout still
    // lives somewhere: the endpoint is this Mac's config, memory files are
    // the server's.
    bool readout = false;
};

inline constexpr std::array<Row, 94> kRows{{
    // General is down to what belongs to the app itself. The eleven rows
    // that used to sit here are filed under the pane a reader would look in.
    {"compress_runs", Pane::General, "Fold unattended work into one line",
     "fold stretch silent unattended autonomous runs tool steps compress worked for",
     Origin::Device, "Autonomous work"},
    {"restore_tabs", Pane::General, "Restore open tabs on restart",
     "restore reopen relaunch startup launch windows tabs session drafts",
     Origin::Device, "Windows"},
    {"confirm_quit", Pane::General, "Ask before quitting with Cmd+Q",
     "quit confirm ask exit close command q prompt accidental",
     Origin::Device, "Windows"},

    {"transcript_width", Pane::Appearance, "Transcript width",
     "reading width column wide comfortable full narrow wrap line length",
     Origin::Device, "Reading width"},
    {"user_font", Pane::Appearance, "Your messages",
     "typeface font family user side messages mine", Origin::Device, "Typeface"},
    {"assistant_font", Pane::Appearance, "Agentcloud's replies",
     "typeface font family assistant replies side answers", Origin::Device,
     "Typeface"},
    {"user_text_size", Pane::Appearance, "Your messages size",
     "text size font size scale user side messages mine smaller larger", Origin::Device,
     "Typeface"},
    {"assistant_text_size", Pane::Appearance, "Replies size",
     "text size font size scale assistant replies side answers smaller larger",
     Origin::Device, "Typeface"},
    {"font", Pane::Appearance, "App font",
     "typeface family text letters serif mono", Origin::Device, "Typeface"},
    {"font_weight", Pane::Appearance, "Font weight",
     "bold regular light emphasis heavier thinner", Origin::Device, "Typeface"},
    {"line_spacing", Pane::Appearance, "Line spacing",
     "line spacing height leading gap dense airy loose tight percent lines",
     Origin::Device, "Typeface"},
    {"text_size", Pane::Appearance, "Text size",
     "text size scale zoom percent bigger smaller reading window 90",
     Origin::Device, "Typeface"},
    {"palette", Pane::Appearance, "Theme",
     "palette theme dark light system named preview appearance colour color "
     "mode night",
     Origin::Device, "Theme"},
    {"theme_rotate", Pane::Appearance, "Rotate theme",
     "rotate cycle interval timer automatic switch", Origin::Device, "Theme"},
    {"accent", Pane::Appearance, "Accent",
     "accent colour color highlight tint blue swatch", Origin::Device, "Theme"},
    {"highlight", Pane::Appearance, "Find highlight",
     "find search highlight match colour color yellow swatch",
     Origin::Device, "Theme"},
    {"background", Pane::Appearance, "Background",
     "background shader window gradient glow aurora lava embers animated preset my shaders solid colour color photo image picture wallpaper",
     Origin::Device, "Theme"},
    {"background_dim", Pane::Appearance, "Background strength",
     "background dim scrim legible readable subtle balanced vivid contrast",
     Origin::Device, "Theme"},
    {"icon_set", Pane::Appearance, "Icon set",
     "icons status marks faces mm3 character set normal glyphs",
     Origin::Device, "Theme"},
    {"station_layout", Pane::Appearance, "Station layout",
     "station workspace workspaces tabs chips layout classic bar cmd",
     Origin::Device, "Theme"},

    {"send_key", Pane::Composer, "Send message with",
     "return enter submit send keyboard chord newline", Origin::Device, "Sending"},
    {"new_line", Pane::Composer, "New line with",
     "return enter newline break paragraph shift", Origin::Device, "Sending", true},
    {"disclosure_chips", Pane::Composer, "Tool, thinking and delivery chips",
     "disclosure chips tool rows thinking delivery open folded default expand strip",
     Origin::Device, "Chips"},

    {"timestamps", Pane::Chat, "Show timestamps",
     "time clock when sent stamp date", Origin::Device, "Reading"},
    {"bare_replies", Pane::Chat, "Agent replies without bubbles",
     "bare replies bubbles plain text column assistant", Origin::Device, "Reading"},
    {"diff_cards", Pane::Chat, "Draw diffs as cards",
     "diff patch unified card code block red green hunks", Origin::Device, "Reading"},
    {"reasoning", Pane::Chat, "Reasoning blocks",
     "reasoning thinking thought chain hide show", Origin::Device, "Reading"},
    {"fold_long", Pane::Chat, "Long messages",
     "fold collapse truncate show more long wall", Origin::Device, "Reading"},
    {"date_dividers", Pane::Chat, "Date dividers",
     "date divider day separator calendar", Origin::Device, "Reading"},
    {"subagents", Pane::Chat, "Finished sub-agents",
     "subagent sub-agent child helper chip finished hide", Origin::Device, "Reading"},
    {"minimap", Pane::Chat, "Chat minimap",
     "minimap overview map scrollbar marks miniature", Origin::Device, "Reading"},
    {"minimap_marks", Pane::Chat, "Marks on the minimap",
     "minimap marks kinds filter tools replies asks events quiet",
     Origin::Device, "Reading"},
    {"apply_mode", Pane::Chat, "Apply my next message",
     "apply steer queue interrupt tool round busy followups running", Origin::Device, "Behavior"},
    {"escape_stops", Pane::Chat, "Esc stops the running turn",
     "escape esc stop interrupt cancel running turn key", Origin::Device, "Behavior"},
    {"auto_name_threads", Pane::Chat, "Name new threads automatically",
     "name title automatic server generated thread naming untitled create",
     Origin::Device, "Behavior"},
    {"jump_latest", Pane::Chat, "Jump to the latest message when you return",
     "jump latest bottom scroll follow return newest tail", Origin::Device, "Behavior"},
    {"yap", Pane::Chat, "Reply length",
     "yap verbose verbosity brief terse chatty length", Origin::Device, "Behavior"},

    {"group_by", Pane::Sidebar, "Group threads by",
     "group sections sidebar space folder status pinned recents flat list",
     Origin::Device, "List"},
    {"sort_order", Pane::Sidebar, "Sort threads by",
     "sort order sidebar oldest newest created recent activity queue server account",
     Origin::Account, "List"},
    {"only_ungrouped", Pane::Sidebar, "Only threads in no group",
     "ungrouped personal filter sidebar space folder none",
     Origin::Device, "List"},
    {"thread_colours", Pane::Sidebar, "Thread colours",
     "thread colour color sidebar mark accent per-thread theme row",
     Origin::Device, "List"},
    {"needs_you_first", Pane::Sidebar, "Needs you first",
     "needs you first attention blocked review section order sidebar",
     Origin::Device, "List"},
    {"show_hidden", Pane::Search, "Show hidden sessions",
     "hidden sessions hide this session regex sidebar inbox tabs search",
     Origin::Device, "Hidden sessions"},
    {"auto_archive", Pane::Sidebar, "Auto-archive",
     "archive age days old automatic tidy", Origin::Device, "List"},

    {"restore_views", Pane::CustomViews, "Your views",
     "custom views saved shelves restore original defaults built-in deleted",
     Origin::Device, "Views"},
    {"find_newest", Pane::Search, "Start from the newest match",
     "find search cmd f newest latest match first order older", Origin::Device, "Find"},

    {"disk_usage", Pane::Storage, "On disk",
     "disk cache storage space bytes clear wipe usage", Origin::Device, "Cache"},
    {"disk_cap", Pane::Storage, "Keep at most on disk",
     "cap limit maximum quota size disk cache bytes", Origin::Device, "Cache"},
    {"memory_usage", Pane::Storage, "Kept in memory",
     "memory retained transcripts catalog clear chat cache ram",
     Origin::Device, "Cache"},
    {"export", Pane::Storage, "Export conversations",
     "export markdown copy save backup folder own", Origin::Device, "Your copies"},

    {"quiet_preset", Pane::Notifications, "Quiet",
     "quiet preset undo default notifications silence session banners one tap",
     Origin::Device, "Quiet"},
    {"notify_show", Pane::Notifications, "Show notifications",
     "notification notify alert banner interrupt post", Origin::Device, "This device"},
    {"notify_sound", Pane::Notifications, "Play a sound",
     "sound audio ping noise alert banner tone", Origin::Device, "This device"},
    {"notify_blocked", Pane::Notifications, "A run is blocked",
     "blocked needs you decision kind banner notify", Origin::Device, "Tell me when"},
    {"notify_waiting", Pane::Notifications, "A run is waiting on you",
     "waiting question ask answer kind banner notify", Origin::Device, "Tell me when"},
    {"notify_finished", Pane::Notifications, "A run finished",
     "finished done complete kind banner notify server account",
     Origin::Account, "Tell me when"},
    {"notify_updates", Pane::Notifications, "An app update is ready",
     "update ready restart new build banner notify", Origin::Device, "Tell me when"},
    {"notify_subagents", Pane::Notifications, "Notify me about sub-agents",
     "subagent sub-agent child helper notify alert", Origin::Device, "Tell me when"},
    {"run_chime", Pane::Notifications, "Chime when a run finishes",
     "chime sound cue finished complete done bell server account",
     Origin::Account, "Sound"},
    {"quiet_hours", Pane::Notifications, "Quiet hours",
     "quiet silence night dnd disturb window hours", Origin::Device, "Sound"},
    {"run_music", Pane::Notifications, "Music while a run works",
     "music loop sound run working foreground synthesised", Origin::Device, "Sound"},
    {"spoken_alerts", Pane::Notifications, "Speak notifications aloud",
     "speak spoken aloud voice alerts focus do not disturb", Origin::Device,
     "Spoken alerts"},
    {"spoken_blocked", Pane::Notifications, "Speak blocked runs",
     "speak spoken aloud blocked failed voice", Origin::Device, "Spoken alerts"},
    {"spoken_waiting", Pane::Notifications, "Speak runs waiting on you",
     "speak spoken aloud waiting question approval voice", Origin::Device,
     "Spoken alerts"},
    {"spoken_finished", Pane::Notifications, "Speak finished runs",
     "speak spoken aloud finished done voice", Origin::Device, "Spoken alerts"},
    {"dock_badge", Pane::Notifications, "Dock badge",
     "dock badge count attention blocked waiting failed unread", Origin::Device,
     "Dock"},
    {"menu_bar_counts", Pane::Notifications,
     "Show working, needs-you and your next meeting",
     "menu bar chip working needs you meeting time counts status", Origin::Device,
     "Menu bar"},

    {"usage_data", Pane::Permissions, "Send settings to your account",
     "sync push account share settings choices server web",
     Origin::Device, "Your account"},
    {"notifications_permission", Pane::Permissions, "Notifications",
     "notifications permission allowed grant macos banner tcc",
     Origin::Device, "macOS", true},
    {"screen_recording", Pane::Permissions, "Screen Recording",
     "screen recording screenshot capture permission allowed grant macos tcc",
     Origin::Device, "macOS", true},

    {"report_bug", Pane::BugReporting, "Report a bug",
     "bug report capture knots screenshot feedback shake",
     Origin::Device, "Reporting"},
    {"native_diffs", Pane::Companion, "Open diffs in Hanabi",
     "diff native browser web companion tabs", Origin::Device, "Opening"},
    {"open_items_in", Pane::Companion, "Open items in",
     "diff task project split pane overlay browser companion destination", Origin::Device, "Opening"},
    {"changed_file_rows", Pane::Companion, "Show changed files as rows",
     "files changed panel added modified mark group docs code tests columns counts",
     Origin::Device, "Changed files"},

    {"endpoint", Pane::Connection, "Endpoint",
     "endpoint host url backend server address dial mock switch settings.json "
     "staging production local",
     Origin::Device, "Backend"},
    {"identity", Pane::Connection, "Signed in as",
     "identity account user who login sign auth server", Origin::FromServer, "Backend",
     true},

    {"default_model", Pane::Model, "Default model",
     "model default server opus fable sonnet gpt muse avocado pick new "
     "conversation start automatic",
     Origin::Sent, "New conversations"},
    {"default_effort", Pane::Model, "Reasoning effort",
     "effort reasoning thinking low medium high xhigh max ladder slow fast server",
     Origin::Sent, "New conversations"},
    {"autocompact", Pane::Model, "Compaction boundary",
     "autocompact compaction boundary percent context server account auto",
     Origin::FromServer, "New conversations", true},
    {"context_detail", Pane::Model, "Full context detail",
     "context meter tokens lifetime cache split last call compaction sub-agent "
     "rollup accounting",
     Origin::Device, "Context"},

    {"memory_files", Pane::Memory, "Memory files",
     "memory remember agent notes files core preferences edit memex recall server",
     Origin::FromServer, "Memory"},
    {"memory_backend", Pane::Memory, "Memory backend",
     "memory backend recall store traditional hindsight",
     Origin::Device, "Memory"},

    {"inbox_triage", Pane::Shortcuts, "Inbox triage keys",
     "triage keys j k e s slash gmail archive pin next previous go home pinned archived keyboard",
     Origin::Device, "Triage"},
    {"global_chords", Pane::Shortcuts, "Global shortcuts",
     "global anywhere desktop chord hotkey summon launcher screenshot",
     Origin::Device, "Shortcuts"},
    {"command_chords", Pane::Shortcuts, "Command shortcuts",
     "shortcut chord keyboard key rebind record reset binding",
     Origin::Device, "Shortcuts"},

    {"slash_commands", Pane::Commands, "Slash commands",
     "slash command verb new model effort btw compact fork composer menu type",
     Origin::Device, "Commands", true},
    {"templates", Pane::Commands, "Saved templates",
     "template saved snippet prompt reuse slash composer menu text",
     Origin::Device, "Templates"},

    {"send_chords", Pane::Labs, "Send chords",
     "experiment chords return modifier queue send now steer flip keycaps hover hint",
     Origin::Device, "Hanabi experiments"},
    {"labs_web", Pane::Labs, "Switches the web owns",
     "experiments web account chief of staff qr code gate overrides opt in server",
     Origin::FromServer, "Agentcloud web experiments", true},

    {"debug_build", Pane::Debug, "This build",
     "debug build version fixtures mock profiling backend instruments",
     Origin::Device, "Instruments", true},
    {"debug_gates", Pane::Debug, "Experiment gates",
     "debug diagnostics gates experiments stored effective labs switches",
     Origin::Device, "Diagnostics", true},

    {"version", Pane::About, "Version",
     "version build about release number commit copy", Origin::Device, "Hanabi", true},
    {"export_prefs", Pane::Sync, "Export settings to another Mac",
     "export settings backup transfer json file another mac", Origin::Device, "This Mac"},
    {"import_prefs", Pane::Sync, "Import settings from another Mac",
     "import settings restore transfer json file another mac merge undo preview",
     Origin::Device, "This Mac"},
}};

// A setting Hanabi does not have, admitted outside the form. The badge says
// which kind of missing it is, because "not built" and "the server cannot
// answer this yet" ask different things of a reader.
enum class Badge { NotBuilt, NeedsApi, WebOnly, Unavailable };

inline constexpr const char* badge_label(Badge b) {
    switch (b) {
        case Badge::NotBuilt: return "Not built";
        case Badge::NeedsApi: return "Needs API";
        case Badge::WebOnly: return "Web only";
        case Badge::Unavailable: return "Unavailable";
    }
    return "Not built";
}

struct Gap {
    const char* id;
    Pane pane;
    const char* title;
    const char* detail;
    const char* keywords;
    Badge badge;
};

// Kept to the gaps a reader would look for on each pane. A gap row is a
// sentence, not a switch: nothing here can be pressed, and that is the
// point of drawing it outside the cards.
inline constexpr std::array<Gap, 28> kGaps{{
    {"gap_smart_log", Pane::General, "Smart log",
     "There is no Smart log surface to enable yet.", "smart log nodes", Badge::NotBuilt},
    {"gap_login", Pane::General, "Open Hanabi at login",
     "Hanabi does not register a login item, so there is no status to show.",
     "login startup open at login menu bar", Badge::NotBuilt},
    {"gap_preview_tabs", Pane::General, "Open conversations in a preview tab",
     "Every conversation opens in a kept tab today.",
     "preview tab kept open", Badge::NotBuilt},
    {"gap_windows", Pane::General, "When many conversations were open",
     "Hanabi has one window and restores its tabs without asking.",
     "many conversations restore windows preview", Badge::NotBuilt},
    {"gap_custom_theme", Pane::Appearance, "Custom theme",
     "Named themes and swatches are the whole choice today.",
     "custom theme colours editor", Badge::NotBuilt},
    {"gap_interface_size", Pane::Appearance, "Interface size",
     "Chrome follows the window zoom; there is no separate step to pick.",
     "interface size zoom chrome scale", Badge::NotBuilt},
    {"gap_window_transparency", Pane::Appearance, "Window transparency",
     "The window is opaque. There is no opacity or blur behind it to set.",
     "window transparency opacity blur translucent see through", Badge::NotBuilt},
    {"gap_chips", Pane::Composer, "Chips one at a time",
     "The strip shows what a conversation offers. Only the disclosure master can be switched.",
     "chips strip model folder nodes harness presets compare dictation collapsed",
     Badge::NotBuilt},
    {"gap_rich_text", Pane::Chat, "Rich text",
     "The composer edits plain text.", "rich text markdown formatting", Badge::NotBuilt},
    {"gap_sticky_prompt", Pane::Chat, "Pin your prompt at the top",
     "Your prompt scrolls with the transcript.",
     "pin prompt sticky top header", Badge::NotBuilt},
    {"gap_confirm_delete", Pane::Chat, "Ask before deleting a session",
     "Hanabi cannot delete a session, so there is nothing to confirm.",
     "delete session confirm ask remove", Badge::NotBuilt},
    {"gap_table_wrap", Pane::Chat, "Wrap table cells",
     "Tables choose their own wrapping.",
     "table cells wrap columns", Badge::NotBuilt},
    {"gap_speech", Pane::Chat, "Speech",
     "There is no dictation, push to talk or reading aloud in this build.",
     "speech voice dictation microphone read aloud push to talk", Badge::NotBuilt},
    {"gap_row_marks", Pane::Sidebar, "Row marks",
     "The marks a row carries cannot be quieted one at a time yet.",
     "row marks pin machines knots harness badge tag dots muted bell archive last updated",
     Badge::NotBuilt},
    {"gap_views_editor", Pane::CustomViews, "Custom view editor",
     "Views are saved from the list itself; there is no editor here.",
     "custom view editor spaces agent tree pinned", Badge::NotBuilt},
    {"gap_message_index", Pane::Search, "Message index",
     "Search reads what this Mac already holds; it does not backfill an index.",
     "index memory maximum size sub-agents archived chats", Badge::NotBuilt},
    {"gap_memory_budgets", Pane::Storage, "Memory budgets",
     "The transcript cache is a fixed handful of threads rather than a size you set.",
     "memory budget keep at most per conversation total retained", Badge::NotBuilt},
    {"gap_chat_notifications", Pane::Notifications, "Chat notifications",
     "There is no chat here yet, so there are no direct messages to keep, no "
     "chat unread in the badge, and no chat Do-not-disturb for speech to honour.",
     "chat direct messages mentions replies unread do not disturb companion",
     Badge::NotBuilt},
    {"gap_usage_data", Pane::Permissions, "Send usage data",
     "Hanabi sends no usage data, so there is no switch to turn off.",
     "usage telemetry analytics privacy dataset", Badge::Unavailable},
    {"gap_companion_destinations", Pane::Companion, "Where tasks and pastes open",
     "Tasks always open in the Companion, and pastes have no viewer yet.",
     "companion tasks pastes split pane open items", Badge::NotBuilt},
    {"gap_harness", Pane::Model, "Harness",
     "A new conversation takes the server's harness; there is no standing pick here.",
     "harness directory context programmatic tool use self-tuning verbosity",
     Badge::NeedsApi},
    {"gap_skills", Pane::Commands, "Skills",
     "Skills cannot be browsed or installed from Settings yet.",
     "skills personal space install catalog create", Badge::NeedsApi},
    {"gap_global_chords", Pane::Shortcuts, "Quick launcher and answer the waiting agent",
     "The desktop chords here are the ones this build registers.",
     "quick launcher push to talk answer waiting agent global hotkey popover",
     Badge::NotBuilt},
    {"gap_auto_approve", Pane::Labs, "Auto-Approve",
     "The server cannot yet mark which approvals need a person, so no client should guess.",
     "auto approve approvals kill switch log sensitive search", Badge::NeedsApi},
    {"gap_chat", Pane::Labs, "Slack and Birdwatch",
     "Neither surface exists in Hanabi, so neither has a switch here.",
     "slack chat rooms birdwatch reactions emoji", Badge::NotBuilt},
    {"gap_debug_instruments", Pane::Debug, "Layout watchdog and hit-target overlay",
     "This build has no instruments to switch on from Settings.",
     "watchdog stall sample verbose logging scroll hitches hit target overlay fixtures",
     Badge::NotBuilt},
    {"gap_changelog", Pane::About, "Changelog",
     "This build carries no release notes to fold open.",
     "changelog release notes versions update", Badge::NotBuilt},
    {"gap_cross_mac_sync", Pane::Sync, "Keep settings in sync across Macs",
     "Account choices follow you. The rest travels as a file you move yourself.",
     "sync across macs folder tabs bundle conflict", Badge::NotBuilt},
}};

inline const Row* find_row(std::string_view id) {
    for (const Row& r : kRows)
        if (id == r.id) return &r;
    return nullptr;
}

inline std::vector<const Row*> rows_in(Pane pane) {
    std::vector<const Row*> out;
    for (const Row& r : kRows)
        if (r.pane == pane) out.push_back(&r);
    return out;
}

inline std::vector<const Gap*> gaps_in(Pane pane) {
    std::vector<const Gap*> out;
    for (const Gap& g : kGaps)
        if (g.pane == pane) out.push_back(&g);
    return out;
}

// The origins a pane actually draws, in registry order. The legend derives
// from this rather than from a list somebody maintains by hand.
inline std::vector<Origin> origins_in(Pane pane) {
    bool present[kOriginCount] = {false, false, false, false};
    for (const Row& r : kRows)
        if (r.pane == pane) present[static_cast<int>(r.origin)] = true;
    std::vector<Origin> out;
    for (int i = 0; i < kOriginCount; ++i)
        if (present[i]) out.push_back(static_cast<Origin>(i));
    return out;
}

inline constexpr int kScoreTitleExact = 1000;
inline constexpr int kScoreTitlePrefix = 800;
inline constexpr int kScoreTitleWord = 600;
inline constexpr int kScoreTitleSubstring = 400;
inline constexpr int kScoreKeywordWord = 300;
inline constexpr int kScoreKeywordSubstring = 200;
inline constexpr int kScorePaneLabel = 120;
inline constexpr int kScoreDetail = 90;
inline constexpr int kScoreOriginLabel = 60;

enum class MatchField { Title, Keyword, PaneLabel, OriginLabel, Detail };

// One search answer: a row a reader can act on, or a gap that tells them
// why they cannot. Exactly one of the two is set.
struct Hit {
    const Row* row = nullptr;
    int score = 0;
    MatchField field = MatchField::Title;
    const Gap* gap = nullptr;

    Pane pane() const { return row != nullptr ? row->pane : gap->pane; }
    const char* title() const { return row != nullptr ? row->title : gap->title; }
    const char* id() const { return row != nullptr ? row->id : gap->id; }
};

inline std::string fold(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in)
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    return out;
}

inline std::string normalize_query(std::string_view raw) {
    size_t b = 0, e = raw.size();
    while (b < e && std::isspace(static_cast<unsigned char>(raw[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(raw[e - 1]))) --e;
    return fold(raw.substr(b, e - b));
}

inline bool word_prefix(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return false;
    size_t at = hay.find(needle);
    while (at != std::string_view::npos) {
        const bool atWordStart =
            at == 0 || hay[at - 1] == ' ' || hay[at - 1] == '-' ||
            hay[at - 1] == '/';
        if (atWordStart) return true;
        at = hay.find(needle, at + 1);
    }
    return false;
}

inline std::vector<Hit> search(std::string_view rawQuery) {
    const std::string q = normalize_query(rawQuery);
    std::vector<Hit> hits;
    if (q.empty()) return hits;

    const auto score_of = [&q](const std::string& title, const std::string& keys,
                               const std::string& pane, const std::string& origin,
                               const std::string& detail, MatchField& field) {
        field = MatchField::Title;
        if (title == q) return kScoreTitleExact;
        if (title.rfind(q, 0) == 0) return kScoreTitlePrefix;
        if (word_prefix(title, q)) return kScoreTitleWord;
        if (title.find(q) != std::string::npos) return kScoreTitleSubstring;
        if (word_prefix(keys, q)) { field = MatchField::Keyword; return kScoreKeywordWord; }
        if (keys.find(q) != std::string::npos) {
            field = MatchField::Keyword;
            return kScoreKeywordSubstring;
        }
        if (pane.find(q) != std::string::npos) {
            field = MatchField::PaneLabel;
            return kScorePaneLabel;
        }
        if (!detail.empty() && detail.find(q) != std::string::npos) {
            field = MatchField::Detail;
            return kScoreDetail;
        }
        if (origin.find(q) != std::string::npos) {
            field = MatchField::OriginLabel;
            return kScoreOriginLabel;
        }
        return 0;
    };

    for (const Row& r : kRows) {
        if (!pane_info(r.pane).listed) continue;
        MatchField field;
        const int score = score_of(fold(r.title), fold(r.keywords),
                                   fold(pane_info(r.pane).label),
                                   fold(origin_mark(r.origin)), "", field);
        if (score > 0) hits.push_back(Hit{&r, score, field, nullptr});
    }
    for (const Gap& g : kGaps) {
        if (!pane_info(g.pane).listed) continue;
        MatchField field;
        const int score = score_of(fold(g.title), fold(g.keywords),
                                   fold(pane_info(g.pane).label), "",
                                   fold(g.detail), field);
        // A gap that matches as well as a real row still answers second:
        // the reader came for a switch, and the admission is the fallback.
        if (score > 0) hits.push_back(Hit{nullptr, score - 1, field, &g});
    }

    std::stable_sort(hits.begin(), hits.end(),
                     [](const Hit& a, const Hit& b) {
                         return a.score > b.score;
                     });
    return hits;
}

inline float reveal_offset(float rowTop, float viewTop, float rowHeight,
                           float viewHeight, float currentOffset) {
    const float relative = rowTop - viewTop + currentOffset;
    const float centred = relative - (viewHeight - rowHeight) * 0.5f;
    return centred < 0.0f ? 0.0f : centred;
}

enum class Zone { Search, Nav, Content };

struct Focus {
    Zone zone = Zone::Search;
    int index = 0;

    friend bool operator==(const Focus& a, const Focus& b) {
        return a.zone == b.zone && a.index == b.index;
    }
};

struct Stops {
    int nav = static_cast<int>(listed_count());
    int content = 0;
    bool searching = false;
    int results = 0;

    int nav_stops() const { return searching ? results : nav; }
    int content_stops() const { return searching ? 0 : content; }
};

inline Focus clamp_focus(Focus f, const Stops& s) {
    if (f.zone == Zone::Nav) {
        const int n = s.nav_stops();
        if (n <= 0) return Focus{Zone::Search, 0};
        f.index = std::clamp(f.index, 0, n - 1);
        return f;
    }
    if (f.zone == Zone::Content) {
        const int n = s.content_stops();
        if (n <= 0) return Focus{Zone::Search, 0};
        f.index = std::clamp(f.index, 0, n - 1);
        return f;
    }
    return Focus{Zone::Search, 0};
}

inline Focus focus_next(Focus f, const Stops& s) {
    f = clamp_focus(f, s);
    switch (f.zone) {
        case Zone::Search:
            if (s.nav_stops() > 0) return Focus{Zone::Nav, 0};
            if (s.content_stops() > 0) return Focus{Zone::Content, 0};
            return Focus{Zone::Search, 0};
        case Zone::Nav:
            if (f.index + 1 < s.nav_stops())
                return Focus{Zone::Nav, f.index + 1};
            if (s.content_stops() > 0) return Focus{Zone::Content, 0};
            return Focus{Zone::Search, 0};
        case Zone::Content:
            if (f.index + 1 < s.content_stops())
                return Focus{Zone::Content, f.index + 1};
            return Focus{Zone::Search, 0};
    }
    return Focus{Zone::Search, 0};
}

inline Focus focus_prev(Focus f, const Stops& s) {
    f = clamp_focus(f, s);
    switch (f.zone) {
        case Zone::Search:
            if (s.content_stops() > 0)
                return Focus{Zone::Content, s.content_stops() - 1};
            if (s.nav_stops() > 0)
                return Focus{Zone::Nav, s.nav_stops() - 1};
            return Focus{Zone::Search, 0};
        case Zone::Nav:
            if (f.index > 0) return Focus{Zone::Nav, f.index - 1};
            return Focus{Zone::Search, 0};
        case Zone::Content:
            if (f.index > 0) return Focus{Zone::Content, f.index - 1};
            if (s.nav_stops() > 0)
                return Focus{Zone::Nav, s.nav_stops() - 1};
            return Focus{Zone::Search, 0};
    }
    return Focus{Zone::Search, 0};
}

inline Focus focus_step_in_zone(Focus f, const Stops& s, int delta) {
    f = clamp_focus(f, s);
    if (f.zone == Zone::Search) return f;
    const int n = f.zone == Zone::Nav ? s.nav_stops() : s.content_stops();
    if (n <= 0) return Focus{Zone::Search, 0};
    f.index = std::clamp(f.index + delta, 0, n - 1);
    return f;
}

}  // namespace hanabi::settings_catalog
