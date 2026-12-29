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
    TaskBoard,
    Shortcuts,  // Keyboard
    Speech,
    Commands,  // Slash Commands
    Skills,
    Store,
    Labs,
    Debug,
    AutoApprove,
    LeavingSoon,
    About,
    Licenses,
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
    // reader learns the thing is missing. Task board follows the reference
    // exactly -- it appears only while its Labs switch is on, and no switch
    // exists here because no feature does.
    bool listed = true;
};

// The tables carry no hand-counted size: std::to_array reads the
// length off the initializer, so adding a row is adding the row.
inline constexpr auto kPanes = std::to_array<PaneInfo>({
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
    {Pane::Slack, Group::App, "Chat", "slack",
     "Chat rooms, reactions and sounds", "chat_bubbles", false},
    {Pane::Connection, Group::Backend, "Connection", "connection",
     "Which backend this window talks to, and who it thinks you are", "network"},
    {Pane::Model, Group::Backend, "Harness & Model", "model",
     "What a new conversation starts on", "cpu"},
    {Pane::Memory, Group::Backend, "Agent Memory", "memory",
     "What the agent remembers about you, as files you can read and edit", "layers"},
    {Pane::TaskBoard, Group::Backend, "Task board", "taskBoard",
     "Your Task board namespace", "home", false},
    {Pane::Shortcuts, Group::Input, "Keyboard", "shortcuts",
     "Chords you can rebind, and the ones the system owns", "keyboard"},
    {Pane::Speech, Group::Input, "Speech", "speech",
     "Push to talk, dictation and reading aloud", "chat_bubbles", false},
    {Pane::Commands, Group::Input, "Slash Commands", "commands",
     "What a slash in the composer can do here", "list_plus"},
    {Pane::Skills, Group::Extend, "Skills", "skills",
     "Personal and Space skills", "skills", false},
    {Pane::Store, Group::Extend, "Store", "store",
     "Plugins from stores you configure, and where they live", "folder_grid"},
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
    {Pane::Licenses, Group::Hanabi, "Open-source licenses", "licenses",
     "What this build carries, and the notices that travel with it", "info"},
    {Pane::Changelog, Group::Hanabi, "Changelog", "changelog",
     "What changed in each version", "list_plus", false},
    {Pane::Sync, Group::Hanabi, "Sync Import/Export", "sync",
     "Your settings as a file, and bringing one back", "drive"},
});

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
inline constexpr auto kAliases = std::to_array<Alias>({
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
    {"plugins", Pane::Store},
    {"plugin-store", Pane::Store},
    {"experiment-labs", Pane::Labs},
    {"sync-import-export", Pane::Sync},
    {"import-export", Pane::Sync},
    {"data", Pane::Storage},
    {"account", Pane::Connection},
    {"open-source-licenses", Pane::Licenses},
    {"credits", Pane::Licenses},
    {"backend", Pane::Connection},
});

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
        case Origin::Account: return "On your account";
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

inline constexpr auto kRows = std::to_array<Row>({
    {"compress_runs", Pane::General, "Fold unattended work",
     "fold stretch silent unattended autonomous runs tool steps compress worked for",
     Origin::Device, "Autonomous work"},
    {"open_at_login", Pane::General, "Open Hanabi at login",
     "login startup open at login menu bar launch", Origin::Device, "Startup"},
    {"restore_tabs", Pane::General, "Restore tabs on restart",
     "restore reopen relaunch startup launch windows tabs session drafts",
     Origin::Device, "Windows"},
    {"confirm_quit", Pane::General, "Quit with Cmd+Q",
     "quit confirm ask exit close command q prompt accidental hold direct twice",
     Origin::Device, "Windows"},
    {"preview_tabs", Pane::General, "Use preview tabs",
     "preview tabs kept open conversation", Origin::Device, "Tabs"},
    {"double_click_tab_handle_zoom", Pane::General, "Double-click tab handle to zoom",
     "double click tab handle zoom multiplex pane pinch", Origin::Device, "Tabs"},
    {"icon_set", Pane::Appearance, "Icon set",
     "icons status marks faces faces character set normal glyphs",
     Origin::Device, "Icons"},
    {"transcript_width", Pane::Appearance, "Transcript width",
     "reading width column wide comfortable full narrow wrap line length",
     Origin::Device, "Reading"},
    {"font", Pane::Appearance, "Font",
     "typeface family text letters serif mono", Origin::Device, "Typeface"},
    {"font_weight", Pane::Appearance, "Weight",
     "font weight bold regular light emphasis heavier thinner", Origin::Device, "Typeface"},
    {"user_font", Pane::Appearance, "Your messages",
     "typeface font family design serif rounded monospaced user side messages mine",
     Origin::Device, "Typeface"},
    {"assistant_font", Pane::Appearance, "Agent replies",
     "typeface font family design serif rounded monospaced assistant replies side answers",
     Origin::Device, "Typeface"},
    {"user_font_weight", Pane::Appearance, "Your messages weight",
     "font weight light regular medium semibold bold user side messages mine",
     Origin::Device, "Typeface"},
    {"assistant_font_weight", Pane::Appearance, "Replies weight",
     "font weight light regular medium semibold bold assistant replies side answers",
     Origin::Device, "Typeface"},
    {"user_text_size", Pane::Appearance, "Your messages size",
     "text size font size points scale user side messages mine smaller larger",
     Origin::Device, "Typeface"},
    {"assistant_text_size", Pane::Appearance, "Replies size",
     "text size font size points scale assistant replies side answers smaller larger",
     Origin::Device, "Typeface"},
    {"code_font", Pane::Appearance, "Code font",
     "code font typeface monospace mono jetbrains menlo monaco fira source blocks diffs",
     Origin::Device, "Typeface"},
    {"code_font_size", Pane::Appearance, "Code size",
     "code size font size points monospace mono blocks inline smaller larger",
     Origin::Device, "Typeface"},
    {"line_spacing", Pane::Appearance, "Line spacing",
     "line spacing height leading gap dense airy loose tight percent lines",
     Origin::Device, "Typeface"},
    {"text_size", Pane::Appearance, "Text size",
     "text size scale zoom percent bigger smaller reading window 90",
     Origin::Device, "Typeface"},
    {"bare_replies", Pane::Appearance, "Plain agent replies",
     "bare replies bubbles plain text column assistant", Origin::Device, "Look"},
    {"station_layout", Pane::Appearance, "Station layout",
     "station workspace workspaces tabs chips layout classic bar cmd",
     Origin::Device, "Look"},
    {"palette", Pane::Appearance, "Theme",
     "palette theme dark light system named preview appearance colour color "
     "mode night",
     Origin::Device, "Theme"},
    {"theme_rotate", Pane::Appearance, "Rotate app theme",
     "rotate theme cycle interval timer automatic switch", Origin::Device, "Theme"},
    {"accent", Pane::Appearance, "Accent",
     "accent colour color highlight tint blue swatch", Origin::Device, "Theme"},
    {"highlight", Pane::Appearance, "Find highlight",
     "find search highlight match colour color yellow swatch",
     Origin::Device, "Theme"},
    {"pane_focus_ring", Pane::Appearance, "Pane focus ring",
     "pane focus ring keyboard", Origin::Device, "Theme"},
    {"pane_ring_strength", Pane::Appearance, "Ring strength",
     "ring strength focus percent", Origin::Device, "Theme"},
    {"background", Pane::Appearance, "Background",
     "background shader window gradient glow aurora lava embers animated preset my shaders solid colour color photo image picture wallpaper",
     Origin::Device, "Background"},
    {"background_dim", Pane::Appearance, "Background strength",
     "background dim scrim legible readable subtle balanced vivid contrast",
     Origin::Device, "Background"},
    {"chip_subagents", Pane::Composer, "Sub-agents",
     "chip sub-agents strip", Origin::Device, "Conversation chips"},
    {"chip_nodes", Pane::Composer, "Nodes",
     "chip nodes machines strip", Origin::Device, "Conversation chips"},
    {"chip_model", Pane::Composer, "Model",
     "chip model strip", Origin::Device, "Conversation chips"},
    {"chip_context", Pane::Composer, "Context",
     "chip context meter strip", Origin::Device, "Conversation chips"},
    {"chip_skills", Pane::Composer, "Skills",
     "chip skills strip", Origin::Device, "Conversation chips"},
    {"chip_changes", Pane::Composer, "Changes",
     "chip changes files strip", Origin::Device, "Conversation chips"},
    {"chip_plan", Pane::Composer, "Plan",
     "chip plan goal strip", Origin::Device, "Conversation chips"},
    {"disclosure_chips", Pane::Composer, "Tools",
     "disclosure chips tool rows thinking delivery open folded default expand strip",
     Origin::Device, "Rows open by default"},
    {"thinking_open_by_default", Pane::Composer, "Thinking",
     "thinking rows open default fold", Origin::Device, "Rows open by default"},
    {"deliveries_open_by_default", Pane::Composer, "Deliveries",
     "deliveries rows open default fold", Origin::Device, "Rows open by default"},
    {"timestamps", Pane::Chat, "Show timestamps",
     "time clock when sent stamp date", Origin::Device, "Timestamps"},
    {"apply_mode", Pane::Chat, "Apply my next message",
     "apply steer queue interrupt tool round busy followups running", Origin::Device, "Autonomous work"},
    {"escape_stops", Pane::Chat, "Esc stops the turn",
     "escape esc stop interrupt cancel running turn key", Origin::Device, "Sending"},
    {"auto_name_threads", Pane::Chat, "Name new threads automatically",
     "name title automatic server generated thread naming untitled create",
     Origin::Device, "Thread names"},
    {"load_earlier_automatically", Pane::Chat, "Load earlier messages automatically",
     "load earlier messages automatically history prefetch", Origin::Device, "navigation"},
    {"jump_latest", Pane::Chat, "Return to latest message",
     "jump latest bottom scroll follow return newest tail", Origin::Device, "navigation"},
    {"open_at_last_message", Pane::Chat, "Open threads at your last message",
     "open threads landing position last message prompt mine scroll start return",
     Origin::Device, "navigation"},
    {"diff_cards", Pane::Chat, "Draw diffs as cards",
     "diff patch unified card code block red green hunks", Origin::Device, "Diffs"},
    {"diff_layout", Pane::Chat, "Diff layout",
     "diff layout stacked split side by side unified columns refactor",
     Origin::Device, "Diffs"},
    {"diff_hide_whitespace", Pane::Chat, "Hide whitespace changes",
     "diff whitespace hide reformat formatter indentation spaces noise",
     Origin::Device, "Diffs"},
    {"diff_colors", Pane::Chat, "Diff colors",
     "diff colors colours red green blue orange colorblind colourblind palette accessible",
     Origin::Device, "Diffs"},
    {"reasoning", Pane::Chat, "Reasoning",
     "reasoning thinking thought chain hide show", Origin::Device, "Reading"},
    {"tool_calls_in_chat", Pane::Chat, "Tool calls in chat",
     "tool calls chat show all hide successful hide all zen quiet transcript errors approvals",
     Origin::Device, "Reading"},
    {"response_streaming", Pane::Chat, "Response streaming",
     "response streaming reply paragraph turn whole live tokens arriving",
     Origin::Device, "Reading"},
    {"fold_background_updates", Pane::Chat, "Fold background updates",
     "fold background updates sub-agent delivery short replaced reply quiet",
     Origin::Device, "Reading"},
    {"render_math", Pane::Chat, "Render math",
     "render math latex equation formula typeset dollar unicode",
     Origin::Device, "Reading"},
    {"fold_long", Pane::Chat, "Fold long messages",
     "fold collapse truncate show more long wall", Origin::Device, "Reading"},
    {"pin_prompt_at_top", Pane::Chat, "Pin prompt at top",
     "pin prompt sticky top header turn question scroll long reply",
     Origin::Device, "Reading"},
    {"broadcast_mode", Pane::Chat, "Broadcast mode",
     "broadcast screen share sharing stream present mask hide email address ip privacy demo",
     Origin::Device, "Reading"},
    {"date_dividers", Pane::Chat, "Date dividers",
     "date divider day separator calendar", Origin::Device, "Reading"},
    {"subagents", Pane::Chat, "Finished sub-agents",
     "subagent sub-agent child helper chip finished hide", Origin::Device, "Reading"},
    {"minimap", Pane::Chat, "Chat minimap",
     "minimap overview map scrollbar marks miniature", Origin::Device, "Reading"},
    {"minimap_marks", Pane::Chat, "Marks on the minimap",
     "minimap marks kinds filter tools replies asks events quiet",
     Origin::Device, "Reading"},
    {"yap", Pane::Chat, "Reply length",
     "yap verbose verbosity brief terse chatty length", Origin::Device, "Reading"},
    {"group_by", Pane::Sidebar, "Group threads by",
     "group sections sidebar space folder status pinned recents flat list",
     Origin::Device, "Thread list"},
    {"sort_order", Pane::Sidebar, "Sort threads by",
     "sort order sidebar oldest newest created recent activity queue server account",
     Origin::Account, "Thread list"},
    {"only_ungrouped", Pane::Sidebar, "Only threads in no group",
     "ungrouped personal filter sidebar space folder none",
     Origin::Device, "Thread list"},
    {"needs_you_first", Pane::Sidebar, "Needs you first",
     "needs you first attention blocked review section order sidebar",
     Origin::Device, "Thread list"},
    {"auto_archive", Pane::Sidebar, "Auto-archive",
     "archive age days old automatic tidy", Origin::Device, "Thread list"},
    {"auto_settle_idle", Pane::Sidebar, "Auto-settle inactive threads",
     "settle settled inactive idle quiet automatic finished tidy section",
     Origin::Device, "Thread list"},
    {"auto_settle_days", Pane::Sidebar, "Days before auto-settle",
     "settle days idle inactive week seven automatic",
     Origin::Device, "Thread list"},
    {"thread_colours", Pane::Sidebar, "Thread colours",
     "thread colour color sidebar mark accent per-thread theme row",
     Origin::Device, "Colours"},
    {"mark_status", Pane::Sidebar, "Status marks",
     "status marks row glyph", Origin::Device, "Thread rows"},
    {"mark_pin", Pane::Sidebar, "Pin on pinned threads",
     "pin pinned row mark", Origin::Device, "Thread rows"},
    {"mark_subagent_total", Pane::Sidebar, "Sub-agent total",
     "sub-agent total row count", Origin::Device, "Thread rows"},
    {"mark_working_subagents", Pane::Sidebar, "Working sub-agents",
     "working sub-agents row count", Origin::Device, "Thread rows"},
    {"mark_last_updated", Pane::Sidebar, "Last updated",
     "last updated age row time", Origin::Device, "Thread rows"},
    {"mark_muted_bell", Pane::Sidebar, "Muted bell",
     "muted bell row mark", Origin::Device, "Thread rows"},
    {"mark_archive", Pane::Sidebar, "Archive mark",
     "archive mark row", Origin::Device, "Thread rows"},
    {"restore_views", Pane::CustomViews, "Saved views",
     "custom views saved shelves restore original defaults built-in deleted",
     Origin::Device, "Sidebar panels"},
    {"search_content", Pane::Search, "Search message content",
     "content messages text body index search inside", Origin::Device,
     "What is searched"},
    {"search_subagents", Pane::Search, "Include sub-agents",
     "sub-agents subagents children search include", Origin::Device,
     "What is searched"},
    {"search_archived", Pane::Search, "Archived chats in Cmd+K",
     "archived chats search command k include", Origin::Device,
     "What is searched"},
    {"search_settings", Pane::Search, "Include settings",
     "settings search include preferences", Origin::Device, "What is searched"},
    {"search_live", Pane::Search, "Live results",
     "live results panel typing search", Origin::Device, "What is searched"},
    {"show_hidden", Pane::Search, "Show hidden sessions",
     "hidden sessions hide this session regex sidebar inbox tabs search",
     Origin::Device, "Hidden sessions"},
    {"hide_matching", Pane::Search, "Hide sessions matching",
     "hide sessions matching regex pattern titles hidden", Origin::Device,
     "Hidden sessions"},
    {"find_newest", Pane::Search, "Newest match first",
     "find search cmd f newest latest match first order older", Origin::Device, "Find in conversation"},
    {"search_index", Pane::Search, "Searchable in memory",
     "index memory searchable conversations size truncated full", Origin::Device,
     "Search index", true},
    {"message_index_size", Pane::Search, "Maximum index size",
     "index memory maximum size ceiling limit searchable bytes",
     Origin::Device, "Search index"},
    {"disk_usage", Pane::Storage, "On disk",
     "disk cache storage space bytes clear wipe usage", Origin::Device, "Disk"},
    {"disk_cap", Pane::Storage, "Maximum on disk",
     "cap limit maximum quota size disk cache bytes", Origin::Device, "Disk"},
    {"memory_usage", Pane::Storage, "Transcripts in memory",
     "memory retained transcripts catalog clear chat cache ram",
     Origin::Device, "Memory"},
    {"transcript_cache_threads", Pane::Storage, "Conversations kept",
     "cache threads conversations kept memory", Origin::Device, "Memory"},
    {"transcript_cache_messages", Pane::Storage, "Keep per conversation",
     "cache messages per conversation memory", Origin::Device, "Memory"},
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
    {"run_chime", Pane::Notifications, "Chime when runs finish",
     "chime sound cue finished complete done bell server account",
     Origin::Account, "Sound"},
    {"quiet_hours", Pane::Notifications, "Quiet hours",
     "quiet silence night dnd disturb window hours", Origin::Device, "Sound"},
    {"run_music", Pane::Notifications, "Music while runs work",
     "music loop sound run working foreground synthesised", Origin::Device, "Sound"},
    {"spoken_alerts", Pane::Notifications, "Speak notifications aloud",
     "speak spoken aloud voice alerts focus do not disturb", Origin::Device,
     "Spoken alerts"},
    {"spoken_blocked", Pane::Notifications, "Speak blocked runs",
     "speak spoken aloud blocked failed voice", Origin::Device, "Spoken alerts"},
    {"spoken_waiting", Pane::Notifications, "Speak waiting-on-you runs",
     "speak spoken aloud waiting question approval voice", Origin::Device,
     "Spoken alerts"},
    {"spoken_finished", Pane::Notifications, "Speak finished runs",
     "speak spoken aloud finished done voice", Origin::Device, "Spoken alerts"},
    {"notify_subagents", Pane::Notifications, "Notify me about sub-agents",
     "subagent sub-agent child helper notify alert", Origin::Device, "Sub-agents"},
    {"dock_badge", Pane::Notifications, "Needs-you Dock badge",
     "dock badge count attention blocked waiting failed unread", Origin::Device,
     "Dock"},
    {"menu_bar_counts", Pane::Notifications,
     "Show working, needs-you and your next meeting",
     "menu bar chip working needs you meeting time counts status", Origin::Device,
     "Menu bar"},
    {"usage_data", Pane::Permissions, "Send settings to your account",
     "sync push account share settings choices server web",
     Origin::Device, "Privacy"},
    {"spotlight_indexing", Pane::Permissions, "Spotlight indexing",
     "spotlight indexing titles search system", Origin::Device, "Privacy"},
    {"notifications_permission", Pane::Permissions, "Notifications",
     "notifications permission allowed grant macos banner tcc",
     Origin::Device, "Permissions", true},
    {"screen_recording", Pane::Permissions, "Screen Recording",
     "screen recording screenshot capture permission allowed grant macos tcc",
     Origin::Device, "Permissions", true},
    {"accessibility_permission", Pane::Permissions, "Accessibility",
     "accessibility app text screenshot capture controls permission allowed grant macos tcc",
     Origin::Device, "Permissions", true},
    {"report_bug", Pane::BugReporting, "Report a bug",
     "bug report capture issues screenshot feedback shake",
     Origin::Device, "Bug reporting"},
    {"native_diffs", Pane::Companion, "Diffs in Hanabi",
     "diff native browser web companion tabs", Origin::Device, "Opening"},
    {"tasks_in_companion", Pane::Companion, "Tasks in Companion",
     "tasks companion browser open", Origin::Device, "Opening"},
    {"open_items_in", Pane::Companion, "Open items",
     "diff task project split pane overlay browser companion destination", Origin::Device, "Opening"},
    {"changed_file_rows", Pane::Companion, "Show as rows",
     "files changed panel added modified mark group docs code tests columns counts",
     Origin::Device, "Changed files"},
    {"endpoint", Pane::Connection, "Endpoint",
     "endpoint host url backend server address dial mock switch settings.json "
     "staging production local",
     Origin::Device, "Server"},
    {"identity", Pane::Connection, "Auth identity",
     "identity account user who login sign auth server", Origin::FromServer, "Server",
     true},
    {"services", Pane::Connection, "Connect a service",
     "connect service services butterfly pelican muse ollama local server "
     "openai provider remote add reload providers folder",
     Origin::FromServer, "Services"},
    {"default_model", Pane::Model, "Model",
     "model default server opus fable sonnet gpt aurora pick new "
     "conversation start automatic",
     Origin::Sent, "New conversations"},
    {"default_effort", Pane::Model, "Reasoning effort",
     "effort reasoning thinking low medium high xhigh max ladder slow fast server",
     Origin::Sent, "New conversations"},
    {"autocompact", Pane::Model, "Autocompact at",
     "autocompact compaction boundary percent context server account auto",
     Origin::FromServer, "New conversations", true},
    {"context_detail", Pane::Model, "Full context detail",
     "context meter tokens lifetime cache split last call compaction sub-agent "
     "rollup accounting",
     Origin::Device, "Context"},
    {"memory_files", Pane::Memory, "Memory files",
     "memory remember agent notes files core preferences edit recall server",
     Origin::FromServer, "Files"},
    {"memory_backend", Pane::Memory, "Memory backend",
     "memory backend recall store traditional hindsight",
     Origin::Device, "Files"},
    {"send_key", Pane::Shortcuts, "Send message with",
     "return enter submit send keyboard chord newline", Origin::Device, "Sending"},
    {"new_line", Pane::Shortcuts, "New line",
     "return enter newline break paragraph shift", Origin::Device, "Sending", true},
    {"inbox_triage", Pane::Shortcuts, "Inbox triage",
     "triage keys j k e s slash gmail archive pin next previous go home pinned archived keyboard",
     Origin::Device, "Inbox triage"},
    {"global_chords", Pane::Shortcuts, "Global shortcuts",
     "global anywhere desktop chord hotkey summon launcher screenshot",
     Origin::Device, "Global"},
    {"command_chords", Pane::Shortcuts, "Command shortcuts",
     "shortcut chord keyboard key rebind record reset binding",
     Origin::Device, "Conversation"},
    {"slash_commands", Pane::Commands, "Slash commands",
     "slash command verb new model effort btw compact fork composer menu type",
     Origin::Device, "Also here", true},
    {"templates", Pane::Commands, "Templates",
     "saved templates template snippet prompt reuse slash composer menu text",
     Origin::Device, "Templates"},
    {"store_catalog", Pane::Store, "Browse plugins",
     "store plugin plugins catalog browse install web app extension search",
     Origin::FromServer, "Plugins"},
    {"store_installed", Pane::Store, "Installed plugins",
     "installed plugins placement sidebar panel picture in picture pip remove uninstall consent permissions",
     Origin::Device, "Plugins"},
    {"store_urls", Pane::Store, "Plugin stores",
     "store url address add remove configure sync installs token settings.json",
     Origin::Device, "Stores"},
    {"send_chords", Pane::Labs, "Send chords",
     "experiment chords return modifier queue send now steer flip keycaps hover hint",
     Origin::Device, "Hanabi experiments"},
    {"node_picker_kinds", Pane::Labs, "Node picker by kind",
     "node picker kinds experiment", Origin::Device, "Hanabi experiments"},
    {"pinch_pane_zoom", Pane::Labs, "Pinch to zoom into panes",
     "pinch zoom panes multiplex trackpad magnification gesture experiment", Origin::Device, "Hanabi experiments"},
    {"element_table_tools", Pane::Labs, "Sort, filter, copy tables",
     "element table tools sort filter copy experiment", Origin::Device, "Element experiments"},
    {"labs_web", Pane::Labs, "Web experiments",
     "experiments web account briefing qr code gate overrides opt in server",
     Origin::FromServer, "Web experiments", true},
    {"debug_build", Pane::Debug, "This build",
     "debug build version fixtures mock profiling backend instruments",
     Origin::Device, "Build", true},
    {"debug_gates", Pane::Debug, "Experiment gates",
     "debug diagnostics gates experiments stored effective labs switches",
     Origin::Device, "Diagnostics", true},
    {"version", Pane::About, "Version",
     "version build about release number commit copy", Origin::Device, "Hanabi", true},
    {"welcome_tour", Pane::About, "Welcome tour",
     "welcome tour first launch getting started introduction cards show again onboarding",
     Origin::Device, "Hanabi"},
    {"privacy", Pane::About, "Privacy",
     "privacy policy telemetry usage data analytics tracking what leaves this mac backend",
     Origin::Device, "Hanabi", true},
    {"open_source_licenses", Pane::About, "Open-source licenses",
     "open source licenses licences credits third party mit apache notices bundled libraries fonts icons",
     Origin::Device, "Hanabi", true},
    {"license_afterhours", Pane::Licenses, "afterhours",
     "license licence notice copyright mit ecs ui framework", Origin::Device, "In the app", true},
    {"license_sokol", Pane::Licenses, "Sokol",
     "license licence notice copyright zlib metal graphics window", Origin::Device, "In the app", true},
    {"license_fontstash", Pane::Licenses, "Fontstash",
     "license licence notice copyright zlib glyph atlas text", Origin::Device, "In the app", true},
    {"license_stb", Pane::Licenses, "stb",
     "license licence notice copyright mit public domain truetype image decode", Origin::Device, "In the app", true},
    {"license_platform_folders", Pane::Licenses, "PlatformFolders",
     "license licence notice copyright mit sago folders", Origin::Device, "In the app", true},
    {"license_fmt", Pane::Licenses, "{fmt}",
     "license licence notice copyright mit formatting", Origin::Device, "In the app", true},
    {"license_magic_enum", Pane::Licenses, "magic_enum",
     "license licence notice copyright mit enums", Origin::Device, "In the app", true},
    {"license_nlohmann_json", Pane::Licenses, "JSON for Modern C++",
     "license licence notice copyright mit nlohmann json", Origin::Device, "In the app", true},
    {"license_cpp_httplib", Pane::Licenses, "cpp-httplib",
     "license licence notice copyright mit http client", Origin::Device, "In the app", true},
    {"license_argh", Pane::Licenses, "argh",
     "license licence notice copyright bsd command line", Origin::Device, "In the app", true},
    {"license_openssl", Pane::Licenses, "OpenSSL",
     "license licence notice copyright apache tls libssl libcrypto", Origin::Device, "In the app", true},
    {"license_roboto", Pane::Licenses, "Roboto",
     "license licence notice copyright apache font interface", Origin::Device, "Bundled with the app", true},
    {"license_jetbrains_mono", Pane::Licenses, "JetBrains Mono",
     "license licence notice copyright ofl open font monospace code", Origin::Device, "Bundled with the app", true},
    {"license_atkinson_hyperlegible", Pane::Licenses, "Atkinson Hyperlegible",
     "license licence notice copyright ofl open font legible braille", Origin::Device, "Bundled with the app", true},
    {"license_lucide", Pane::Licenses, "Lucide and Feather icons",
     "license licence notice copyright isc mit icons atlas", Origin::Device, "Bundled with the app", true},
    {"license_macos", Pane::Licenses, "macOS frameworks and Python",
     "license licence notice copyright system cocoa metal webkit python standard library", Origin::Device, "Not bundled", true},
    {"export_prefs", Pane::Sync, "Export settings",
     "export settings backup transfer json file another mac", Origin::Device, "Move to another Mac"},
    {"import_prefs", Pane::Sync, "Import settings",
     "import settings restore transfer json file another mac merge undo preview",
     Origin::Device, "Move to another Mac"},
});

// A setting Hanabi does not have, admitted outside the form. The badge says
// which kind of missing it is, because "not built" and "the server cannot
// answer this yet" ask different things of a reader.
enum class Badge { NotBuilt, NeedsApi, WebOnly, Unavailable };

inline constexpr const char* badge_label(Badge b) {
    switch (b) {
        case Badge::NotBuilt: return "Not built";
        case Badge::NeedsApi: return "Needs server support";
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
inline constexpr auto kGaps = std::to_array<Gap>({
    {"gap_smart_log", Pane::General, "Smart log", "", "smart log nodes", Badge::NotBuilt},
    {"gap_windows", Pane::General, "Many open conversations",
     "Hanabi has one window.",
     "many conversations restore windows preview quit close archived windows zoom",
     Badge::NotBuilt},
    {"gap_custom_theme", Pane::Appearance, "Custom theme", "",
     "custom theme colours editor", Badge::NotBuilt},
    {"gap_interface_size", Pane::Appearance, "Interface size", "Use window zoom.",
     "interface size zoom chrome scale", Badge::NotBuilt},
    {"gap_window_transparency", Pane::Appearance, "Window transparency", "",
     "window transparency opacity blur translucent see through desktop companion face",
     Badge::NotBuilt},
    {"gap_terminal", Pane::Appearance, "Terminal", "",
     "terminal font cursor scrollback padding blink", Badge::NotBuilt},
    {"gap_background_photos", Pane::Appearance, "Several background photos",
     "One photo, fitted and centred.",
     "background photos gif tile fit change every colour", Badge::NotBuilt},
    {"gap_chips", Pane::Composer, "Parent, links and dictation chips", "",
     "chips parent fork artifacts diffs links tasks scheduled folder workspace presets compare dictation collapsed",
     Badge::NotBuilt},
    {"gap_rich_text", Pane::Chat, "Rich text", "",
     "rich text markdown formatting", Badge::NotBuilt},
    {"gap_confirm_delete", Pane::Chat, "Confirm session deletion",
     "Sessions can't be deleted here.",
     "delete session confirm ask remove", Badge::NotBuilt},
    {"gap_table_wrap", Pane::Chat, "Wrap table cells", "",
     "table cells wrap columns mentions sub-agents session links artifacts",
     Badge::NotBuilt},
    {"gap_speech", Pane::Chat, "Speech",
     "Spoken alerts work; dictation and reading aloud don't exist.",
     "speech voice dictation microphone read aloud push to talk", Badge::NotBuilt},
    {"gap_auto_settle_merged", Pane::Sidebar, "Auto-settle merged threads",
     "No backend reports a thread's linked change.",
     "settle merged closed linked change pull request keep threads with a pr",
     Badge::NeedsApi},
    {"gap_row_marks", Pane::Sidebar, "Machines, tasks and tag dots", "",
     "row marks machines tasks harness badge tag dots two-line separate chats",
     Badge::NotBuilt},
    {"gap_views_editor", Pane::CustomViews, "Pack shelves and chat views", "",
     "custom view pack shelf chat spaces agent tree", Badge::NotBuilt},
    {"gap_memory_budgets", Pane::Storage, "Memory budgets in bytes",
     "Counts are above; byte budgets aren't measured yet.",
     "memory budget keep at most bytes retained total", Badge::NotBuilt},
    {"gap_chat_notifications", Pane::Notifications, "Chat notifications", "",
     "chat direct messages mentions replies unread do not disturb companion",
     Badge::NotBuilt},
    {"gap_usage_data", Pane::Permissions, "Send usage data", "Hanabi sends none.",
     "usage telemetry analytics privacy dataset local layout log", Badge::Unavailable},
    {"gap_companion_destinations", Pane::Companion, "Pastes in Companion", "",
     "companion pastes paste viewer", Badge::NotBuilt},
    {"gap_harness", Pane::Model, "Harness",
     "New conversations use the server default.",
     "harness directory context programmatic tool use self-tuning fast mode",
     Badge::NeedsApi},
    {"gap_memory_scope", Pane::Memory, "Shared and legacy memory", "",
     "memory shared space legacy folder upload", Badge::NeedsApi},
    {"gap_skills", Pane::Commands, "Skills", "",
     "skills personal shared install catalog create share", Badge::NeedsApi},
    {"gap_global_chords", Pane::Shortcuts, "Quick Launcher and answer the waiting agent",
     "", "quick launcher push to talk answer waiting agent global hotkey popover",
     Badge::NotBuilt},
    {"gap_auto_approve", Pane::Labs, "Auto-Approve", "",
     "auto approve approvals kill switch log sensitive search", Badge::NeedsApi},
    {"gap_chat", Pane::Labs, "Chat and boards", "",
     "chat rooms boards reactions emoji calendar file browser", Badge::NotBuilt},
    {"gap_element_looks", Pane::Labs, "Element looks",
     "Cards draw one look.",
     "element badges progress cards pinned timers calendars skeletons", Badge::NotBuilt},
    {"gap_debug_instruments", Pane::Debug, "Layout watchdog and hit-target overlay",
     "", "watchdog stall sample verbose logging scroll hitches hit target overlay fixtures",
     Badge::NotBuilt},
    {"gap_changelog", Pane::About, "Changelog", "",
     "changelog release notes versions update signing", Badge::NotBuilt},
    {"gap_cross_mac_sync", Pane::Sync, "Keep settings in sync across Macs",
     "Account choices follow you; move the rest as a file.",
     "sync across macs folder tabs bundle conflict", Badge::NotBuilt},
});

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
