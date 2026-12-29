#pragma once

// A tab that is not a conversation.
//
// The tab strip keys everything off a session id string, which is exactly
// what a surface needs: a RESERVED id no thread can have. Settings was the
// first of these; the layout document needs the whole vocabulary at once,
// because a pane kind invented after three panes exist means rewriting their
// ids. So this file names every surface the reference can draw, the payload
// a reserved id may carry (two Spaces are two tabs, and restore comes free),
// where a surface is presented, whether opening its shelf row carves the
// sidebar list or opens a pane, and whether it may tear off into a window of
// its own. No other file spells the prefix.
//
// Kinds that are layout rather than surfaces -- a session, a New Conversation
// panel, a Multiplex group, an empty grid cell -- are here too, as reserved
// ids, because the loader's one safety rule needs them: nothing reserved is
// ever dialed at the backend as though it named a thread. That includes a
// kind this build does not know. An unknown reserved id is not a conversation
// that failed to load; it is a part of a layout from a newer build, and it
// says so on screen instead of disappearing.
//
// Pure and header-only so a unit test can hold the round trip.

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ecs::model {

enum class Surface {
    Settings,
    Spaces,
    Space,
    Calendar,
    Welcome,
    Nodes,
    TaskBoard,
    Automations,
    Artifacts,
    Search,
    Subagents,
    Files,
    Chat,
    ChatView,
    ChatThread,
    Terminal,
    LocalTerminal,
    Companion,
    History,
    Briefing,
    AgentTree,
    Browser,
    Multiplex,
};

// Where a surface lives when something opens it. The answer sits on the
// surface rather than at each entrance, so no entrance can forget it. Every
// pane in the inventory is a tab; Companion is the one surface with a window
// of its own, which is also why it is the one tab kind a drag will not take.
enum class Presentation { Tab, OwnWindow, Modal };

// What pressing a built-in shelf row does. Most rows select and carve the
// sidebar list under them. The boards open a pane and leave the sidebar
// selection exactly where it was. Calendar is the odd one: it selects, then
// swaps the list below the shelf for its own.
enum class ShelfActivation { CarveList, OpenPane, SelectAndSwapList };

struct SurfaceDef {
    Surface surface;
    std::string_view name;   // the stored spelling; one surface, one name
    std::string_view title;  // the chip's label
    Presentation presentation = Presentation::Tab;
    // Does drawing it need the session catalog? A surface that does says
    // the catalog is unavailable rather than asking the backend about a
    // reserved id.
    bool needsCatalog = false;
};

inline constexpr std::array<SurfaceDef, 23> kSurfaceDefs = {{
    {Surface::Settings, "settings", "Settings"},
    {Surface::Spaces, "spaces", "Spaces", Presentation::Tab, true},
    {Surface::Space, "space", "Space", Presentation::Tab, true},
    {Surface::Calendar, "calendar", "Calendar"},
    {Surface::Welcome, "welcome", "Welcome"},
    {Surface::Nodes, "nodes", "Nodes", Presentation::Tab, true},
    {Surface::TaskBoard, "taskBoard", "Task board"},
    {Surface::Automations, "automations", "Automations"},
    {Surface::Artifacts, "artifacts", "Artifacts", Presentation::Tab, true},
    {Surface::Search, "search", "Search", Presentation::Tab, true},
    {Surface::Subagents, "subagents", "Sub-agents", Presentation::Tab, true},
    {Surface::Files, "files", "Files"},
    {Surface::Chat, "chat", "Chat"},
    {Surface::ChatView, "chatView", "Chat"},
    {Surface::ChatThread, "chatThread", "Chat thread"},
    {Surface::Terminal, "terminal", "Terminal"},
    {Surface::LocalTerminal, "localTerminal", "Terminal"},
    {Surface::Companion, "companion", "Companion", Presentation::OwnWindow, true},
    {Surface::History, "history", "History"},
    {Surface::Briefing, "briefing", "Briefing", Presentation::Tab, true},
    {Surface::AgentTree, "agentTree", "Agent tree", Presentation::Tab, true},
    {Surface::Browser, "browser", "Browser"},
    {Surface::Multiplex, "multiplex", "Multiplex view"},
}};

[[nodiscard]] inline const SurfaceDef& surface_def(Surface surface) {
    for (const SurfaceDef& def : kSurfaceDefs)
        if (def.surface == surface) return def;
    return kSurfaceDefs.front();
}

// The scheme is one a session id can never be: ids from the backend are
// opaque tokens, and nothing mints one with a colon and a slash.
inline constexpr std::string_view kSurfacePrefix = "hanabi:surface/";
// Layout panels that are not surfaces. A New Conversation panel keeps the
// reference's spelling, because its id is also its draft key; a group and an
// empty cell name layout nodes, so they carry the node id.
inline constexpr std::string_view kNewPanelPrefix = "new:";
inline constexpr std::string_view kGroupTabPrefix = "hanabi:group/";
inline constexpr std::string_view kEmptyCellPrefix = "hanabi:empty/";
inline constexpr std::string_view kUnknownNodePrefix = "hanabi:unknown/";

[[nodiscard]] inline std::string_view surface_name(Surface surface) {
    return surface_def(surface).name;
}

// The chip's label. Not a thread title: a surface has no summary to read.
[[nodiscard]] inline std::string_view surface_title(Surface surface) {
    return surface_def(surface).title;
}

[[nodiscard]] inline Presentation surface_presentation(Surface surface) {
    return surface_def(surface).presentation;
}

[[nodiscard]] inline std::optional<Surface> surface_named(std::string_view name) {
    for (const SurfaceDef& def : kSurfaceDefs)
        if (def.name == name) return def.surface;
    // Spellings a stored layout may carry for a surface that already has a
    // name here: the web's all-lowercase briefing, and the lowercase
    // forms of the kinds whose stored name has a capital in it. Reading one
    // must not turn a known pane into an unknown one.
    if (name == "briefing") return Surface::Briefing;
    if (name == "chatview") return Surface::ChatView;
    if (name == "chatthread") return Surface::ChatThread;
    if (name == "localterminal") return Surface::LocalTerminal;
    if (name == "agenttree") return Surface::AgentTree;
    return std::nullopt;
}

// --- Payloads -------------------------------------------------------------
// A payload rides in the id as `?q=...`, percent-encoded with the characters
// that would end the value or start another one taken out of the allowed set.
// An empty value spells the bare name, so a surface with nothing to say has
// exactly one id. Reads cap the value, because an id comes back off disk and
// a hand-edited file should not be able to put a megabyte in a tab.

inline constexpr std::size_t kMaxSurfacePayload = 512;

[[nodiscard]] inline std::string encode_surface_payload(std::string_view value) {
    static constexpr std::string_view kAllowed = "-._~!$'()*,;/:@";
    static constexpr std::string_view kHex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : value) {
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                           (c >= '0' && c <= '9') ||
                           kAllowed.find(static_cast<char>(c)) != std::string_view::npos;
        if (plain) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

[[nodiscard]] inline std::string decode_surface_payload(std::string_view value) {
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    std::string out;
    std::size_t characters = 0;
    for (std::size_t i = 0; i < value.size();) {
        if (value[i] == '&' || value[i] == '#') break;  // the value is over
        unsigned char byte = static_cast<unsigned char>(value[i]);
        std::size_t used = 1;
        if (value[i] == '%' && i + 2 < value.size() && hex(value[i + 1]) >= 0 &&
            hex(value[i + 2]) >= 0) {
            byte = static_cast<unsigned char>(hex(value[i + 1]) * 16 + hex(value[i + 2]));
            used = 3;
        }
        // The cap counts characters, not bytes, and it stops on a boundary:
        // half a sequence is not a shorter payload, it is a broken one.
        if ((byte & 0xC0) != 0x80) {
            if (characters == kMaxSurfacePayload) break;
            ++characters;
        }
        out.push_back(static_cast<char>(byte));
        i += used;
    }
    return out;
}

struct SurfaceRef {
    Surface surface = Surface::Settings;
    std::string payload;
    bool operator==(const SurfaceRef&) const = default;
};

[[nodiscard]] inline std::string surface_tab_id(Surface surface, std::string_view payload = {}) {
    std::string id = std::string(kSurfacePrefix) + std::string(surface_name(surface));
    if (!payload.empty()) id += "?q=" + encode_surface_payload(payload);
    return id;
}

[[nodiscard]] inline std::string surface_tab_id(const SurfaceRef& ref) {
    return surface_tab_id(ref.surface, ref.payload);
}

// The kind word in a reserved surface id, known or not. Empty when the id is
// not in the surface scheme at all.
[[nodiscard]] inline std::string_view surface_kind_word(std::string_view id) {
    if (id.substr(0, kSurfacePrefix.size()) != kSurfacePrefix) return {};
    const std::string_view rest = id.substr(kSurfacePrefix.size());
    return rest.substr(0, rest.find('?'));
}

// The id a tab carries, back to the surface and payload it names -- or
// nothing, which covers both an ordinary conversation and a reserved kind
// this build does not know. `is_reserved_tab` is what tells those apart.
[[nodiscard]] inline std::optional<SurfaceRef> surface_ref_of(std::string_view id) {
    const std::string_view name = surface_kind_word(id);
    if (name.empty()) return std::nullopt;
    const auto surface = surface_named(name);
    if (!surface) return std::nullopt;
    SurfaceRef ref;
    ref.surface = *surface;
    const std::string_view rest = id.substr(kSurfacePrefix.size() + name.size());
    if (rest.substr(0, 3) == "?q=") ref.payload = decode_surface_payload(rest.substr(3));
    return ref;
}

[[nodiscard]] inline std::optional<Surface> surface_of(std::string_view id) {
    const auto ref = surface_ref_of(id);
    if (!ref) return std::nullopt;
    return ref->surface;
}

// Anything the backend must never be asked about: every surface, known or
// not, plus the layout panels. This is the containment rule the reserved-id
// type exists for, so it is deliberately wider than "a surface I recognize".
[[nodiscard]] inline bool is_reserved_tab(std::string_view id) {
    const auto carries = [&](std::string_view prefix) {
        return id.size() > prefix.size() && id.substr(0, prefix.size()) == prefix;
    };
    return carries(kSurfacePrefix) || carries(kNewPanelPrefix) || carries(kGroupTabPrefix) ||
           carries(kEmptyCellPrefix) || carries(kUnknownNodePrefix);
}

[[nodiscard]] inline bool is_surface_tab(std::string_view id) { return is_reserved_tab(id); }

// Whether a pane showing this id is showing the settings surface.
[[nodiscard]] inline bool is_settings_tab(std::string_view id) {
    return surface_of(id) == Surface::Settings;
}

[[nodiscard]] inline bool is_new_panel(std::string_view id) {
    return id.size() > kNewPanelPrefix.size() &&
           id.substr(0, kNewPanelPrefix.size()) == kNewPanelPrefix;
}
[[nodiscard]] inline bool is_group_tab(std::string_view id) {
    return id.substr(0, kGroupTabPrefix.size()) == kGroupTabPrefix;
}
[[nodiscard]] inline bool is_empty_cell(std::string_view id) {
    return id.substr(0, kEmptyCellPrefix.size()) == kEmptyCellPrefix;
}
[[nodiscard]] inline bool is_unknown_tab(std::string_view id) {
    if (id.substr(0, kUnknownNodePrefix.size()) == kUnknownNodePrefix) return true;
    return !surface_kind_word(id).empty() && !surface_of(id);
}

// A chip's label for any reserved id. A group names itself in the document,
// so the strip asks the document first and only falls back to this.
[[nodiscard]] inline std::string_view reserved_tab_title(std::string_view id) {
    if (const auto surface = surface_of(id)) return surface_title(*surface);
    if (is_new_panel(id)) return "New Conversation";
    if (is_group_tab(id)) return "Multiplex view";
    if (is_empty_cell(id)) return "Empty";
    if (is_unknown_tab(id)) return "Unknown kind";
    return {};
}

// Tear-off and Move Tab to New Window share one rule: every conversation and
// every surface may go, except a surface that already has a window of its
// own. An empty cell stays where it is -- it is a hole in a grid, not a tab
// somebody chose -- and so does a kind this build cannot draw.
[[nodiscard]] inline bool can_tear_off(std::string_view id) {
    if (id.empty() || is_empty_cell(id) || is_unknown_tab(id)) return false;
    if (const auto surface = surface_of(id))
        return surface_presentation(*surface) != Presentation::OwnWindow;
    return true;
}

// The shelf divider, keyed by the built-in's id. The sidebar lane adds the
// rows; the rule for what a row does lives here so a row and its pane cannot
// disagree about it.
[[nodiscard]] inline ShelfActivation shelf_activation(std::string_view builtInId) {
    if (builtInId == "automations" || builtInId == "artifacts" || builtInId == "spaces" ||
        builtInId == "agentTree" || builtInId == "agenttree" || builtInId == "taskBoard")
        return ShelfActivation::OpenPane;
    if (builtInId == "calendar") return ShelfActivation::SelectAndSwapList;
    return ShelfActivation::CarveList;
}

// --- What a pane says when it cannot draw its surface ---------------------
// One place for the words, because "blank" is the failure these exist to
// prevent: a layout from a newer build, a board whose catalog has not landed
// yet, and an empty grid cell are three different sentences.

struct PanelPlaceholder {
    std::string_view title;
    std::string_view body;
    std::string_view action;  // empty when there is nothing to press
};

[[nodiscard]] inline std::optional<PanelPlaceholder> panel_placeholder(std::string_view id,
                                                                        bool catalogLoaded) {
    if (is_unknown_tab(id))
        return PanelPlaceholder{"Needs a newer Hanabi",
                                "This part of your layout uses a newer format.", ""};
    if (is_empty_cell(id))
        return PanelPlaceholder{"Nothing here yet", "", "Create new chat"};
    if (const auto surface = surface_of(id); surface && surface_def(*surface).needsCatalog &&
                                             !catalogLoaded)
        return PanelPlaceholder{"Catalog unavailable",
                                "This pane reads the conversation list, and it hasn't "
                                "loaded yet.",
                                ""};
    return std::nullopt;
}

// --- Panel-tab verbs ------------------------------------------------------
//
// A panel copy is another id, never a second node for one id. Search already
// keeps its query and filters by tab id, and a web page already carries an
// instance in its payload, so those are the kinds a copy can be independent
// for. A conversation is not here: its id is the thread, and the document and
// its bridges deliberately hold one node for it. Singleton boards are not
// here either, because their query or scroll state is the board's, not a
// tab's; opening one again should focus it rather than grow a mirror.
//
// Search spells a copy after the payload (`&copy=2`). The payload reader has
// always stopped at `&`, so an older build reads the same search and a layout
// that comes back through one doesn't turn the copy number into query text.

[[nodiscard]] inline bool can_duplicate_panel_tab(std::string_view id) {
    const auto surface = surface_of(id);
    return surface == Surface::Search || surface == Surface::Browser;
}

// Names go further than copies. A board or a Space may need a name the reader
// chose even when there's only one of it, and terminal kinds an imported
// layout carries keep a name here even though this build hasn't got an
// emulator to draw behind one. Settings and Welcome stay themselves.
[[nodiscard]] inline bool can_rename_panel_tab(std::string_view id) {
    if (is_group_tab(id)) return true;
    const auto surface = surface_of(id);
    if (!surface) return false;
    switch (*surface) {
        case Surface::Search:
        case Surface::Browser:
        case Surface::Space:
        case Surface::Spaces:
        case Surface::Nodes:
        case Surface::Artifacts:
        case Surface::Subagents:
        case Surface::Terminal:
        case Surface::LocalTerminal: return true;
        default: return false;
    }
}

inline constexpr std::size_t kMaxTabNameCharacters = 60;

// A tab name somebody typed, trimmed, or nothing when it can't be one. The
// cap counts characters rather than bytes, for the payload cap's reason.
[[nodiscard]] inline std::optional<std::string> clean_tab_name(std::string_view name) {
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.remove_prefix(1);
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.remove_suffix(1);
    if (name.empty()) return std::nullopt;
    std::size_t characters = 0;
    for (const unsigned char c : name) {
        if (c < 0x20 || c == 0x7f) return std::nullopt;
        if ((c & 0xC0) != 0x80) ++characters;
    }
    if (characters > kMaxTabNameCharacters) return std::nullopt;
    return std::string(name);
}

// The copy number a panel id carries: 1 for the original spelling, two or
// more for a copy. A malformed or hand-edited suffix is not a copy number.
[[nodiscard]] inline int panel_copy_number(std::string_view id) {
    const std::size_t at = id.rfind("&copy=");
    if (at == std::string_view::npos) return 1;
    const std::string_view digits = id.substr(at + 6);
    if (digits.empty() || digits.size() > 4) return 1;
    int number = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') return 1;
        number = number * 10 + (c - '0');
    }
    return number >= 2 ? number : 1;
}

[[nodiscard]] inline std::string panel_tab_without_copy(std::string_view id) {
    if (panel_copy_number(id) == 1) return std::string(id);
    return std::string(id.substr(0, id.rfind("&copy=")));
}

[[nodiscard]] inline std::string panel_copy_id(std::string_view id, int number) {
    std::string out = panel_tab_without_copy(id);
    if (number < 2) return out;
    if (out.find('?') == std::string::npos) out += "?q=";
    out += "&copy=" + std::to_string(number);
    return out;
}

// The next copy nobody is holding. Callers pass every item the document knows,
// closed tabs included: reopening a closed Search shouldn't meet a live copy
// that took its id while it was away.
[[nodiscard]] inline std::string fresh_panel_copy_id(
    std::string_view id, const std::vector<std::string>& taken) {
    for (int number = 2; number < 10000; ++number) {
        const std::string candidate = panel_copy_id(id, number);
        bool held = false;
        for (const std::string& other : taken) held = held || other == candidate;
        if (!held) return candidate;
    }
    return {};
}

// The reserved id the rename prompt carries when it is asking for a SAVED
// VIEW's name rather than a conversation's new title. A scheme, not a
// session, in the same family as the surface ids.
inline constexpr std::string_view kRenameWorkspacePrefix = "hanabi:workspace/rename/";
inline constexpr const char* kSaveViewPrompt = "hanabi:view/new";
// ... and the prefix it carries when RENAMING a saved view the reader made:
// the view's store id follows. Never a built-in -- the store refuses those,
// and the menu does not offer it.
inline constexpr std::string_view kRenameViewPrefix = "hanabi:view/rename/";
[[nodiscard]] inline std::optional<std::string_view> renaming_view(std::string_view prompt) {
    if (prompt.size() <= kRenameViewPrefix.size() ||
        prompt.substr(0, kRenameViewPrefix.size()) != kRenameViewPrefix)
        return std::nullopt;
    return prompt.substr(kRenameViewPrefix.size());
}

// ... and two for the web-app folders (api/folders_wire.h): a NEW folder's
// name, with the thread to file into it once it exists, and a folder's new
// name, with its id.
inline constexpr std::string_view kNewFolderPrefix = "hanabi:folder/new/";
inline constexpr std::string_view kRenameFolderPrefix = "hanabi:folder/rename/";
// A panel tab's own name, with the tab id after the prefix. This names the
// tab in the layout document; it never renames a conversation behind it.
inline constexpr std::string_view kRenameTabPrefix = "hanabi:tab/rename/";
// The list options menu's "Choose date…": the prompt takes a YYYY-MM-DD.
inline constexpr std::string_view kLastActiveDatePrompt = "hanabi:last_active/date";
[[nodiscard]] inline std::optional<std::string_view> prompt_arg(std::string_view prompt,
                                                                std::string_view prefix) {
    if (prompt.size() < prefix.size() || prompt.substr(0, prefix.size()) != prefix)
        return std::nullopt;
    return prompt.substr(prefix.size());
}

}  // namespace ecs::model
