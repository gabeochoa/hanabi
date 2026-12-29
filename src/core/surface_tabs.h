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
// ... and a thread group's (core/thread_groups.h): a new group's
// name, where the threads waiting for it ride on the bulk state
// because a selection is a list, and a group's new name with its id.
inline constexpr std::string_view kNewGroupPrompt = "hanabi:thread-group/new";
inline constexpr std::string_view kRenameGroupPrefix = "hanabi:thread-group/rename/";
// The list options menu's "Choose date…": the prompt takes a YYYY-MM-DD.
inline constexpr std::string_view kLastActiveDatePrompt = "hanabi:last_active/date";
[[nodiscard]] inline std::optional<std::string_view> prompt_arg(std::string_view prompt,
                                                                std::string_view prefix) {
    if (prompt.size() < prefix.size() || prompt.substr(0, prefix.size()) != prefix)
        return std::nullopt;
    return prompt.substr(prefix.size());
}

}  // namespace ecs::model
