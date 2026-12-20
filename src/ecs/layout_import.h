#pragma once

// A layout written by another client, read into this one's document.
//
// The path is entirely the reader's -- nothing here knows where another
// program keeps its state, or what that program is called -- and the file is
// only ever opened for reading. What this client saves goes to its own store
// (layout_json.h), so pointing it at somebody else's layout can't rewrite the
// layout it was pointed at.
//
// The two documents hold the same idea in different words, which is the whole
// job here:
//
//   the reference    windows are groups carrying a `window` record, nodes say
//                    `type`, a frame is [x, y, width, height], focus is
//                    `focus`, items name their payload in a field per kind
//                    (a chat's `room`, a view's `view`), the closed stack says
//                    where a node came `from`, and duplicates are
//                    `allowDuplicateItems`
//   this client      windows hold a root and an `info`, nodes say `kind`, a
//                    frame is an object, focus is `focused`, every item key
//                    is the tab id itself with any payload in `?q=`, the
//                    closed stack carries an `origin`
//
// Reading is tolerant in the direction that costs the reader nothing. A node
// or item kind this build has never heard of keeps its place in the tree as an
// unknown, fields nobody here recognizes ride along in `extra`, and a missing
// item record doesn't lose the panel that named it. Only a file that isn't a
// layout at all is refused, and it says so rather than opening empty.
//
// A file in this client's own spelling imports too, through the same parser
// its own store uses, and so does an export envelope that wraps the document
// under `layout_document` with sidebar state beside it. The bare reference
// document doesn't carry sidebar width or its fold -- those live with the
// other client's preferences -- so the import says whether the file stated
// them, and a caller that gets no answer keeps this client's own.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "../appearance_overrides.h"
#include "layout_json.h"

namespace ecs::model {

// --- Where the reader said the file is ------------------------------------

struct LayoutFileSelection {
    std::string value;          // as written, before `~` or a base directory
    bool fromSettings = false;  // a relative path then reads from that file
};

// One launch's choice, most explicit first: the command line, then the
// environment, then the local settings file. Empty everywhere is no import,
// which is the ordinary launch.
[[nodiscard]] inline LayoutFileSelection layout_file_selection(const std::string& commandLine,
                                                                const std::string& environment,
                                                                const std::string& settings) {
    if (!commandLine.empty()) return {commandLine, false};
    if (!environment.empty()) return {environment, false};
    if (!settings.empty()) return {settings, true};
    return {};
}

// `~` and `~/...` mean the reader's home. `~name` is left alone: guessing at
// another account's home from a config file isn't this client's business, and
// the file simply won't be found. A relative path reads from `base`, which the
// caller sets to the settings file's directory for a path written there and
// to the working directory for one typed at launch.
[[nodiscard]] inline std::filesystem::path layout_file_path(const std::string& value,
                                                              const std::string& home,
                                                              const std::filesystem::path& base) {
    if (value.empty()) return {};
    std::filesystem::path path;
    if ((value == "~" || value.rfind("~/", 0) == 0) && !home.empty()) {
        path = std::filesystem::path(home);
        if (value.size() > 2) path /= value.substr(2);
    } else {
        path = std::filesystem::path(value);
    }
    if (path.is_relative() && !base.empty()) path = base / path;
    std::error_code ec;
    const std::filesystem::path normal = std::filesystem::weakly_canonical(path, ec);
    return ec ? path : normal;
}

// Whether two paths name one file, symlinks and hard links included. The
// caller uses it to keep an import from ever being this client's own store,
// because that's the one path a save would legitimately write.
[[nodiscard]] inline bool layout_same_file(const std::filesystem::path& a,
                                           const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    if (std::filesystem::exists(a, ec) && std::filesystem::exists(b, ec))
        return std::filesystem::equivalent(a, b, ec) && !ec;
    const auto settled = [](const std::filesystem::path& path) {
        std::error_code err;
        // Resolve as much as exists, so a symlinked directory can't hide the
        // store behind a second spelling of its parent.
        if (const auto real = std::filesystem::canonical(path, err); !err) return real;
        err.clear();
        const auto parent = std::filesystem::canonical(path.parent_path(), err);
        if (!err && !parent.empty()) return parent / path.filename();
        return std::filesystem::weakly_canonical(path, err);
    };
    return settled(a) == settled(b);
}

// --- The import itself ------------------------------------------------------

struct LayoutImport {
    std::optional<LayoutDocument> document;
    std::string error;  // plain words, never anything out of the file
    // Whether the file actually said. A bare reference document carries
    // neither, and inventing a width would move a sidebar the reader placed.
    bool sidebarCollapsedStated = false;
    bool sidebarWidthStated = false;
};

namespace layout_import_detail {

using json = nlohmann::json;

inline std::string text(const json& in, const char* key) {
    return in.is_object() && in.contains(key) && in[key].is_string()
               ? in[key].get<std::string>()
               : std::string{};
}

inline std::optional<bool> flag(const json& in, std::initializer_list<const char*> keys) {
    for (const char* key : keys)
        if (in.is_object() && in.contains(key) && in[key].is_boolean())
            return in[key].get<bool>();
    return std::nullopt;
}

inline std::optional<double> number(const json& in, std::initializer_list<const char*> keys) {
    for (const char* key : keys)
        if (in.is_object() && in.contains(key) && in[key].is_number()) {
            const double value = in[key].get<double>();
            if (std::isfinite(value)) return value;
        }
    return std::nullopt;
}

inline json extra_of(const json& in, std::initializer_list<const char*> known) {
    return layout_detail::extra_of(in, known);
}

// A node this build can't draw, kept whole and in place. `kind` is written
// into the raw object because that's the word this client's own parser needs
// to keep the node on the next launch; without it, saving an import would
// produce a store that refuses to load.
inline LayoutNode unknown_node(const json& in, const std::string& kind) {
    LayoutNode node;
    node.kind = LayoutNode::Kind::Unknown;
    node.id = text(in, "id");
    node.raw = in.is_object() ? in : json{{"imported", in}};
    node.raw["kind"] = kind.empty() ? std::string("unknown") : kind;
    return node;
}

inline std::optional<LayoutFrame> frame_of(const json& in) {
    if (in.is_array() && in.size() >= 4) {
        for (std::size_t i = 0; i < 4; ++i)
            if (!in[i].is_number()) return std::nullopt;
        LayoutFrame frame{in[0].get<double>(), in[1].get<double>(), in[2].get<double>(),
                          in[3].get<double>()};
        if (!(frame.width > 0.0) || !(frame.height > 0.0) || !std::isfinite(frame.width) ||
            !std::isfinite(frame.height))
            return std::nullopt;
        return frame;
    }
    return layout_detail::frame_from(in);
}

inline LayoutWindowInfo window_info(const json& in) {
    LayoutWindowInfo info;
    if (!in.is_object()) return info;
    info.extra = extra_of(in, {"frame", "sidebar", "showsSidebar", "focus", "focused"});
    if (in.contains("frame")) info.frame = frame_of(in["frame"]);
    // Whether this window has a sidebar at all, which is not the fold: a main
    // window standing collapsed still has one.
    info.showsSidebar = flag(in, {"showsSidebar", "sidebar"}).value_or(true);
    info.focused = text(in, "focused");
    if (info.focused.empty()) info.focused = text(in, "focus");
    return info;
}

// The kind word and payload a foreign item key carries: `<scheme>:<word>`,
// with an optional `?q=` payload. The scheme is the other client's name for
// itself and nothing here needs to know it, so any scheme reads the same way.
struct ForeignKey {
    std::string word;
    std::string payload;
    bool schemed = false;
};

inline ForeignKey foreign_key(std::string_view key) {
    ForeignKey out;
    const std::size_t colon = key.find(':');
    if (colon == std::string_view::npos || colon == 0) return out;
    std::string_view rest = key.substr(colon + 1);
    // This client's own surface ids carry a slash after the scheme. One of
    // those arriving in a foreign file still names the word that follows it.
    if (const std::size_t slash = rest.rfind('/'); slash != std::string_view::npos)
        rest = rest.substr(slash + 1);
    out.schemed = true;
    out.word = std::string(rest.substr(0, rest.find('?')));
    const std::size_t q = rest.find("?q=");
    if (q != std::string_view::npos) out.payload = decode_surface_payload(rest.substr(q + 3));
    return out;
}

inline bool usable_word(const std::string& word) {
    return !word.empty() && word.size() <= 64 &&
           std::all_of(word.begin(), word.end(), [](unsigned char c) {
               return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-';
           });
}

// What a payload field says, as text. Ids arrive as strings in every document
// anyone has measured, but a number is a perfectly good id and dropping the
// panel over its type would be silly.
inline std::string scalar(const json& in, const char* key) {
    if (!in.is_object() || !in.contains(key)) return {};
    const json& value = in[key];
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number() || value.is_boolean()) return value.dump();
    return {};
}

struct Translator {
    LayoutDocument doc;
    // Every spelling a panel might use for an item, mapped to the tab id this
    // client will use for it.
    std::map<std::string, std::string> keys;

    // One item record. The tab id is built from what the item IS rather than
    // from the key it was filed under, so a chat room becomes this client's
    // chat surface with the room in its payload, and a kind nobody here has
    // heard of becomes a reserved id the loader will never dial.
    std::string item(const std::string& sourceKey, const json& in) {
        std::string kind = text(in, "kind");
        const ForeignKey filed = foreign_key(
            text(in, "key").empty() ? sourceKey : text(in, "key"));
        if (kind.empty() || kind == "unknown")
            kind = filed.word.empty() ? std::string("session") : filed.word;

        std::string id;
        std::string stored = kind;
        if (kind == "session") {
            id = scalar(in, "session");
            if (id.empty()) id = sourceKey;
        } else if (kind == "new") {
            std::string uuid = scalar(in, "uuid");
            if (uuid.empty() && sourceKey.rfind(std::string(kNewPanelPrefix), 0) == 0)
                uuid = sourceKey.substr(kNewPanelPrefix.size());
            // A new-conversation tab with no id of its own still opens a
            // composer; it just can't be told from a second one, and the
            // document's duplicate rule settles that.
            id = std::string(kNewPanelPrefix) + (uuid.empty() ? std::string("imported") : uuid);
        } else if (kind == "emptyCell") {
            std::string uuid = scalar(in, "uuid");
            if (uuid.empty()) uuid = filed.payload;
            id = std::string(kEmptyCellPrefix) + (uuid.empty() ? std::string("imported") : uuid);
        } else {
            // The payload names the thing the surface shows. An explicit field
            // wins over the key's `?q=`, because the field is what the other
            // client read back.
            std::string payload;
            for (const char* field : {"room", "view", "space", "spaceId", "thread", "threadId",
                                      "session", "sessionId", "query", "q", "path", "folder",
                                      "terminal", "date", "id", "uuid"}) {
                payload = scalar(in, field);
                if (!payload.empty()) break;
            }
            if (payload.empty()) payload = filed.payload;
            if (const auto surface = surface_named(kind)) {
                id = surface_tab_id(*surface, payload);
                stored = std::string(surface_name(*surface));
            } else if (usable_word(kind)) {
                id = std::string(kSurfacePrefix) + kind;
                if (!payload.empty()) id += "?q=" + encode_surface_payload(payload);
            } else {
                id = std::string(kUnknownNodePrefix) + "item";
                stored = "unknown";
            }
        }
        if (id.empty()) id = sourceKey;

        LayoutItem entry = layout_item_for(id);
        entry.kind = stored;
        // Everything else rides along, the stored title and theme included: a
        // conversation this client can't attach yet still gets a readable tab
        // out of it, and a field added by a newer build survives the trip.
        entry.extra = extra_of(in, {"kind", "key", "session", "pinned", "isPinned", "preview"});
        entry.pinned = flag(in, {"pinned", "isPinned"}).value_or(false);
        entry.preview = flag(in, {"preview"}).value_or(false);
        doc.items.try_emplace(id, std::move(entry));
        return id;
    }

    void items(const json& in) {
        if (!in.is_object()) return;
        for (const auto& [key, value] : in.items()) {
            if (!value.is_object()) continue;
            const std::string id = item(key, value);
            keys[key] = id;
            // A panel may name the session where the record is filed under
            // something else, and an `unknown` record carries its key inside
            // itself. Both are the same item, so both spellings find it.
            for (const char* alias : {"session", "key"})
                if (const std::string other = scalar(value, alias); !other.empty())
                    keys.try_emplace(other, id);
        }
    }

    // The tab id for a panel's item, inventing a record when the file didn't
    // carry one. The panel is on screen in the other client either way.
    std::string item_for_panel(const std::string& sourceKey) {
        if (const auto known = keys.find(sourceKey); known != keys.end()) return known->second;
        json invented = json::object();
        const ForeignKey filed = foreign_key(sourceKey);
        if (sourceKey.rfind(std::string(kNewPanelPrefix), 0) == 0)
            invented["kind"] = "new";
        else if (filed.schemed && (surface_named(filed.word) || !filed.payload.empty() ||
                                   filed.word == "emptyCell" || filed.word == "new"))
            invented["kind"] = filed.word;
        else
            invented["kind"] = "session";
        const std::string id = item(sourceKey, invented);
        keys[sourceKey] = id;
        return id;
    }

    LayoutNode node(const json& in, int depth = 0) {
        if (!in.is_object() || depth > 64) return unknown_node(in, "unknown");
        std::string type = text(in, "type");
        if (type.empty()) type = text(in, "kind");
        if (type == "panel") {
            const std::string sourceKey = scalar(in, "item");
            if (sourceKey.empty()) return unknown_node(in, "unknown");
            LayoutNode out = layout_panel(text(in, "id"), item_for_panel(sourceKey));
            out.extra = extra_of(in, {"type", "kind", "id", "item"});
            return out;
        }
        if (type == "tabs") {
            if (in.contains("children") && !in["children"].is_array())
                return unknown_node(in, "unknown");
            std::vector<LayoutNode> children;
            if (in.contains("children"))
                for (const auto& child : in["children"])
                    children.push_back(node(child, depth + 1));
            LayoutNode out = layout_tabs(text(in, "id"), std::move(children));
            out.extra = extra_of(in, {"type", "kind", "id", "children", "selected"});
            if (const std::string selected = text(in, "selected"); !selected.empty())
                out.selected = selected;
            return out;
        }
        if (type == "split") {
            if (!in.contains("children") || !in["children"].is_array() ||
                in["children"].empty())
                return unknown_node(in, "unknown");
            std::vector<LayoutNode> children;
            for (const auto& child : in["children"]) children.push_back(node(child, depth + 1));
            std::vector<double> sizes;
            if (in.contains("sizes") && in["sizes"].is_array())
                for (const auto& size : in["sizes"])
                    if (size.is_number()) sizes.push_back(size.get<double>());
            const std::string axis = text(in, "axis");
            // Row and column name what's on screen. The older spellings name
            // the divider, and the legacy migration already settled which is
            // which, so this reads them the same way.
            const bool column = axis == "column" || axis == "vertical";
            LayoutNode out = layout_split(text(in, "id"),
                                          column ? LayoutAxis::Column : LayoutAxis::Row,
                                          std::move(children), std::move(sizes));
            out.extra = extra_of(in, {"type", "kind", "id", "axis", "children", "sizes"});
            if (!axis.empty() && axis != "row" && axis != "column" && axis != "vertical" &&
                axis != "horizontal")
                out.extra["importedAxis"] = axis;
            return out;
        }
        if (type == "group") {
            if (!in.contains("child") || !in["child"].is_object())
                return unknown_node(in, "unknown");
            LayoutNode out =
                layout_group(text(in, "id"), text(in, "name"), node(in["child"], depth + 1));
            out.extra =
                extra_of(in, {"type", "kind", "id", "name", "theme", "child", "window"});
            out.theme = text(in, "theme");
            if (in.contains("theme") && out.theme.empty()) out.extra["theme"] = in["theme"];
            if (in.contains("window") && in["window"].is_object())
                out.window = window_info(in["window"]);
            return out;
        }
        return unknown_node(in, type);
    }

    // One window. The reference makes it a group so a window and a Multiplex
    // are the same shape; here the window is the window and its child is the
    // root, with the group's id kept as the window's so the closed stack's
    // origins still name something real.
    LayoutWindow window(const json& in) {
        LayoutWindow out;
        LayoutNode root = node(in);
        if (root.kind == LayoutNode::Kind::Group && root.window) {
            out.id = root.id;
            out.info = *root.window;
            out.extra = root.extra;
            if (!root.name.empty() && root.name != "Multiplex view")
                out.extra["name"] = root.name;
            if (!root.theme.empty()) out.extra["theme"] = root.theme;
            out.root = root.children.empty() ? layout_tabs("") : std::move(root.children.front());
            return out;
        }
        out.id = text(in, "id");
        if (in.contains("window") && in["window"].is_object())
            out.info = window_info(in["window"]);
        else if (in.contains("info") && in["info"].is_object())
            out.info = window_info(in["info"]);
        out.root = std::move(root);
        return out;
    }

    ClosedEntry closed_entry(const json& in) {
        ClosedEntry out;
        out.id = text(in, "id");
        out.extra = extra_of(in, {"id", "node", "from", "origin"});
        out.node = node(in.contains("node") ? in["node"] : json::object());
        const json from = in.contains("from") && in["from"].is_object() ? in["from"]
                          : in.contains("origin") && in["origin"].is_object() ? in["origin"]
                                                                                : json::object();
        ClosedOrigin& origin = out.origin;
        origin.extra = extra_of(from, {"window", "parent", "index", "ancestors", "sibling",
                                       "siblingBefore", "splitAxis", "splitIndex", "wasFocused",
                                       "wasSelected", "how"});
        origin.window = text(from, "window");
        origin.parent = text(from, "parent");
        if (const auto index = number(from, {"index"}); index && *index >= 0.0)
            origin.index = static_cast<std::size_t>(*index);
        if (from.contains("ancestors") && from["ancestors"].is_array())
            for (const auto& id : from["ancestors"])
                if (id.is_string()) origin.ancestors.push_back(id.get<std::string>());
        origin.sibling = text(from, "sibling");
        origin.siblingBefore = flag(from, {"siblingBefore"}).value_or(true);
        origin.wasFocused = flag(from, {"wasFocused"}).value_or(false);
        origin.wasSelected = flag(from, {"wasSelected"}).value_or(false);
        origin.how = text(from, "how");
        if (origin.how.empty()) origin.how = "tab";
        // Split sizes without the axis they were measured on can't rebuild a
        // pane, and inventing the axis would reopen it on the wrong side.
        // They stay in `extra`, where a reader of the store can still see them.
        if (const std::string axis = text(from, "splitAxis"); !axis.empty()) {
            origin.splitAxis =
                axis == "column" || axis == "vertical" ? LayoutAxis::Column : LayoutAxis::Row;
            if (from.contains("splitSizes") && from["splitSizes"].is_array())
                for (const auto& size : from["splitSizes"])
                    if (size.is_number()) origin.splitSizes.push_back(size.get<double>());
            origin.extra.erase("splitSizes");
            if (const auto at = number(from, {"splitIndex"}); at && *at >= 0.0)
                origin.splitIndex = static_cast<std::size_t>(*at);
        }
        return out;
    }
};

// Minted ids must not collide with imported ones. This client's ids end in a
// number after a dash, so the counter starts past the largest one in the file.
inline void note_id(const std::string& id, long long& next) {
    const std::size_t dash = id.rfind('-');
    if (dash == std::string::npos || dash + 1 == id.size()) return;
    long long value = 0;
    for (std::size_t i = dash + 1; i < id.size(); ++i) {
        if (std::isdigit(static_cast<unsigned char>(id[i])) == 0) return;
        value = value * 10 + (id[i] - '0');
        if (value > 1000000000LL) return;
    }
    next = std::max(next, value + 1);
}

inline void note_ids(const LayoutNode& node, long long& next) {
    note_id(node.id, next);
    for (const LayoutNode& child : node.children) note_ids(child, next);
}

// `sidebarObject` is the document's own sidebar record, where a bare
// `collapsed` or `width` can only mean the sidebar. Beside the document those
// words could belong to anything, so only the spelled-out names count.
inline void sidebar_state(const json& in, LayoutImport& out, bool onlyUnstated,
                          bool sidebarObject = false) {
    if (!out.document) return;
    if (const auto collapsed =
            sidebarObject ? flag(in, {"collapsed", "isCollapsed", "sidebarCollapsed"})
                          : flag(in, {"sidebarCollapsed"});
        collapsed && !(onlyUnstated && out.sidebarCollapsedStated)) {
        out.document->sidebar.collapsed = *collapsed;
        out.sidebarCollapsedStated = true;
    }
    if (const auto width = sidebarObject
                               ? number(in, {"width", "preferredWidth", "sidebarWidth"})
                               : number(in, {"sidebarWidth"});
        width && *width > 0.0 && !(onlyUnstated && out.sidebarWidthStated)) {
        out.document->sidebar.width = *width;
        out.sidebarWidthStated = true;
    }
}

}  // namespace layout_import_detail

// The document in `in`, or the reason there isn't one. An export envelope is
// unwrapped here rather than by the caller, because the sidebar state beside
// the document is part of the same answer.
[[nodiscard]] inline LayoutImport layout_import_from_json(const nlohmann::json& in) {
    using namespace layout_import_detail;
    LayoutImport out;
    const json* document = &in;
    json envelopeSettings = json::object();
    if (in.is_object() && in.contains("layout_document") && in["layout_document"].is_object()) {
        document = &in["layout_document"];
        if (in.contains("settings") && in["settings"].is_object())
            envelopeSettings = in["settings"];
    }
    const json& source = *document;
    if (!source.is_object() || !source.contains("windows") || !source["windows"].is_array()) {
        out.error = "the file is not a layout document";
        return out;
    }
    if (source["windows"].empty()) {
        out.error = "the layout has no windows";
        return out;
    }

    // This client's own spelling, which the store's parser already owns.
    const bool own = std::any_of(source["windows"].begin(), source["windows"].end(),
                                 [](const json& w) { return w.is_object() && w.contains("root"); });
    if (own) {
        auto parsed = layout_document_from_json(source);
        if (!parsed) {
            out.error = "the layout does not hold together";
            return out;
        }
        out.document = std::move(*parsed);
        if (source.contains("sidebar") && source["sidebar"].is_object()) {
            out.sidebarCollapsedStated = source["sidebar"].contains("collapsed");
            out.sidebarWidthStated = source["sidebar"].contains("width");
        }
        sidebar_state(envelopeSettings, out, true);
        return out;
    }

    Translator translator;
    LayoutDocument& doc = translator.doc;
    doc.extra = extra_of(source, {"schema", "version", "windows", "items", "closed", "sidebar",
                                  "settings", "activeWindow", "active", "focusedWindow",
                                  "sidebarCollapsed", "sidebarWidth", "nextId"});
    if (source.contains("settings") && source["settings"].is_object()) {
        const json& settings = source["settings"];
        doc.settings.extra = extra_of(settings, {"maxDepth", "minFraction", "duplicates",
                                                 "allowDuplicateItems"});
        if (const auto depth = number(settings, {"maxDepth"}))
            doc.settings.maxDepth = static_cast<int>(*depth);
        if (const auto fraction = number(settings, {"minFraction"}))
            doc.settings.minFraction = *fraction;
        doc.settings.duplicates =
            flag(settings, {"duplicates", "allowDuplicateItems"}).value_or(false);
    }
    if (source.contains("items")) translator.items(source["items"]);
    for (const auto& entry : source["windows"])
        if (entry.is_object()) doc.windows.push_back(translator.window(entry));
    if (doc.windows.empty()) {
        out.error = "the layout has no windows";
        return out;
    }
    if (source.contains("closed") && source["closed"].is_array())
        for (const auto& entry : source["closed"])
            if (entry.is_object() && entry.contains("node"))
                doc.closed.push_back(translator.closed_entry(entry));

    // Which window opens. This client draws one live window (#620) and keeps
    // the rest in the document, undrawn and unharmed, so the choice is which
    // one the reader was working in: the one the file names, else the first
    // with a sidebar, because a torn-off tab doesn't get one.
    std::string active = text(source, "activeWindow");
    if (active.empty()) active = text(source, "focusedWindow");
    if (active.empty()) active = text(source, "active");
    if (doc.window(active) == nullptr) {
        active = doc.windows.front().id;
        for (const LayoutWindow& window : doc.windows)
            if (window.info.showsSidebar) {
                active = window.id;
                break;
            }
    }
    doc.activeWindow = active;

    long long next = 1;
    for (const LayoutWindow& window : doc.windows) {
        note_id(window.id, next);
        note_ids(window.root, next);
    }
    for (const ClosedEntry& entry : doc.closed) {
        note_id(entry.id, next);
        note_ids(entry.node, next);
    }
    doc.nextId = next;
    // A tree deeper than its own stated limit is a tree the other client drew
    // anyway. Widening the limit to hold it beats refusing the layout.
    for (const LayoutWindow& window : doc.windows)
        doc.settings.maxDepth = std::max(doc.settings.maxDepth, layout_depth(window.root));

    out.document = std::move(doc);
    if (source.contains("sidebar") && source["sidebar"].is_object()) {
        out.document->sidebar.extra =
            extra_of(source["sidebar"], {"collapsed", "isCollapsed", "width", "preferredWidth"});
        sidebar_state(source["sidebar"], out, false, true);
    }
    sidebar_state(source, out, true);
    sidebar_state(envelopeSettings, out, true);

    normalize_document(*out.document);
    std::string why;
    if (!validate_document(*out.document, &why)) {
        out.document.reset();
        out.error = "the layout does not hold together (" + why + ")";
    }
    return out;
}

// Read the file, and only read it. Nothing here creates a backup, a temporary
// file, or a directory beside it; the source's bytes and modification time are
// the other client's to move.
[[nodiscard]] inline LayoutImport load_layout_import(const std::filesystem::path& path) {
    LayoutImport out;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        out.error = "the file does not exist or is not a regular file";
        return out;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        out.error = "the file cannot be read";
        return out;
    }
    const nlohmann::json parsed = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded()) {
        out.error = "the file is not valid JSON";
        return out;
    }
    return layout_import_from_json(parsed);
}

// The live window's size, for a caller that has to create a window before it
// can draw anything. Position isn't here: the backend's window has no place
// to put one, so a frame's origin stays in the document until it does.
[[nodiscard]] inline std::pair<int, int> layout_window_size(const LayoutDocument& doc,
                                                             int fallbackWidth,
                                                             int fallbackHeight) {
    const LayoutWindow* window = doc.live_window();
    if (window == nullptr || !window->info.frame) return {fallbackWidth, fallbackHeight};
    const auto settled = [](double value, int fallback) {
        if (!(value > 0.0) || !std::isfinite(value)) return fallback;
        return static_cast<int>(std::clamp(std::lround(value), 320L, 12000L));
    };
    return {settled(window->info.frame->width, fallbackWidth),
            settled(window->info.frame->height, fallbackHeight)};
}


// The per-thread themes a document stored on its items, for the looks this
// client actually files. Every stored name stays on its item either way,
// so a theme that arrives in a later build is still there to read; what
// doesn't happen is a name nobody filed turning into a nearby palette.
// Conversations and chats only, because furniture wears the app theme.
[[nodiscard]] inline std::map<std::string, std::string> imported_thread_themes(
    const LayoutDocument& doc) {
    std::map<std::string, std::string> out;
    for (const auto& [id, item] : doc.items) {
        if (item.kind != "session" && item.kind.rfind("metachat", 0) != 0)
            continue;
        if (!item.extra.is_object() || !item.extra.contains("theme") ||
            !item.extra["theme"].is_string())
            continue;
        if (const auto choice = hanabi::appearance_file::stored_thread_theme(
                item.extra["theme"].get<std::string>()))
            out[id] = *choice;
    }
    return out;
}

}  // namespace ecs::model
