#pragma once

// The layout document on disk, and the one-time migration into it.
//
// `layout-document.json` sits beside the settings file and is the save: the
// live document, its closed stack and its named groups. There is no library
// of saved layouts to keep in step with it, because the reference has none
// either -- what you closed and what you named are the record.
//
// Reading is strict about shape and forgiving about vocabulary. A file that
// is not a document is refused whole, so the caller can keep the previous
// backup and fall back; a node kind, an item kind or a field this build does
// not know is kept as it arrived, so passing through an older build does not
// downgrade a layout. Writing validates first and touches nothing when the
// document will not keep, and it only refreshes the backup from a file that
// still parses -- a rejected file must not be able to take the last good copy
// with it.
//
// Migration reads what the flat model left behind, once: the tab-groups JSON
// with its selections and kept tabs, the open and pinned tab lists, the split
// ratio or the pane shares, and behind those the older two-pane record and the
// last session. A saved layout comes back as the tree it already was.

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "layout_ops.h"
#include "tab_groups_json.h"

namespace ecs::model {

namespace layout_detail {

inline nlohmann::json extra_of(const nlohmann::json& in, std::initializer_list<const char*> known) {
    nlohmann::json out = nlohmann::json::object();
    if (!in.is_object()) return out;
    for (const auto& [key, value] : in.items())
        if (std::find(known.begin(), known.end(), key) == known.end()) out[key] = value;
    return out;
}

inline nlohmann::json with_extra(const nlohmann::json& extra) {
    return extra.is_object() ? extra : nlohmann::json::object();
}

inline std::string text_of(const nlohmann::json& in, const char* key, std::string fallback = {}) {
    return in.contains(key) && in[key].is_string() ? in[key].get<std::string>() : fallback;
}

inline nlohmann::json frame_json(const LayoutFrame& frame) {
    return {{"x", frame.x}, {"y", frame.y}, {"width", frame.width}, {"height", frame.height}};
}

inline std::optional<LayoutFrame> frame_from(const nlohmann::json& in) {
    if (!in.is_object()) return std::nullopt;
    LayoutFrame frame;
    frame.x = in.value("x", 0.0);
    frame.y = in.value("y", 0.0);
    frame.width = in.value("width", 0.0);
    frame.height = in.value("height", 0.0);
    if (!(frame.width > 0.0) || !(frame.height > 0.0)) return std::nullopt;
    return frame;
}

inline nlohmann::json window_info_json(const LayoutWindowInfo& info) {
    nlohmann::json out = with_extra(info.extra);
    if (info.frame) out["frame"] = frame_json(*info.frame);
    out["showsSidebar"] = info.showsSidebar;
    if (!info.focused.empty()) out["focused"] = info.focused;
    return out;
}

inline LayoutWindowInfo window_info_from(const nlohmann::json& in) {
    LayoutWindowInfo info;
    if (!in.is_object()) return info;
    info.extra = extra_of(in, {"frame", "showsSidebar", "focused"});
    if (in.contains("frame")) info.frame = frame_from(in["frame"]);
    info.showsSidebar = in.value("showsSidebar", true);
    info.focused = text_of(in, "focused");
    return info;
}

inline nlohmann::json node_json(const LayoutNode& node) {
    if (node.kind == LayoutNode::Kind::Unknown) {
        nlohmann::json out = node.raw.is_object() ? node.raw : nlohmann::json::object();
        if (!out.contains("id")) out["id"] = node.id;
        return out;
    }
    nlohmann::json out = with_extra(node.extra);
    out["id"] = node.id;
    switch (node.kind) {
        case LayoutNode::Kind::Panel:
            out["kind"] = "panel";
            out["item"] = node.item;
            break;
        case LayoutNode::Kind::Tabs: {
            out["kind"] = "tabs";
            out["children"] = nlohmann::json::array();
            for (const LayoutNode& child : node.children) out["children"].push_back(node_json(child));
            if (!node.selected.empty()) out["selected"] = node.selected;
            break;
        }
        case LayoutNode::Kind::Split: {
            out["kind"] = "split";
            out["axis"] = node.axis == LayoutAxis::Row ? "row" : "column";
            out["children"] = nlohmann::json::array();
            for (const LayoutNode& child : node.children) out["children"].push_back(node_json(child));
            out["sizes"] = node.sizes;
            break;
        }
        case LayoutNode::Kind::Group:
            out["kind"] = "group";
            out["name"] = node.name;
            if (!node.theme.empty()) out["theme"] = node.theme;
            if (!node.children.empty()) out["child"] = node_json(node.children.front());
            if (node.window) out["window"] = window_info_json(*node.window);
            break;
        case LayoutNode::Kind::Unknown: break;
    }
    return out;
}

// Nothing when the shape is not a node at all. A kind this build does not
// know is a node, kept whole.
inline std::optional<LayoutNode> node_from(const nlohmann::json& in, int depth = 0) {
    if (!in.is_object() || depth > 64) return std::nullopt;
    const std::string kind = text_of(in, "kind");
    if (kind.empty()) return std::nullopt;
    LayoutNode node;
    node.id = text_of(in, "id");
    const auto children = [&](const char* key) -> std::optional<std::vector<LayoutNode>> {
        std::vector<LayoutNode> out;
        if (!in.contains(key)) return out;
        if (!in[key].is_array()) return std::nullopt;
        for (const auto& child : in[key]) {
            auto parsed = node_from(child, depth + 1);
            if (!parsed) return std::nullopt;
            out.push_back(std::move(*parsed));
        }
        return out;
    };
    if (kind == "panel") {
        node.kind = LayoutNode::Kind::Panel;
        node.extra = extra_of(in, {"kind", "id", "item"});
        node.item = text_of(in, "item");
        if (node.item.empty()) return std::nullopt;
    } else if (kind == "tabs") {
        node.kind = LayoutNode::Kind::Tabs;
        node.extra = extra_of(in, {"kind", "id", "children", "selected"});
        auto kids = children("children");
        if (!kids) return std::nullopt;
        node.children = std::move(*kids);
        node.selected = text_of(in, "selected");
    } else if (kind == "split") {
        node.kind = LayoutNode::Kind::Split;
        node.extra = extra_of(in, {"kind", "id", "axis", "children", "sizes"});
        node.axis = text_of(in, "axis", "row") == "column" ? LayoutAxis::Column : LayoutAxis::Row;
        auto kids = children("children");
        if (!kids) return std::nullopt;
        node.children = std::move(*kids);
        if (in.contains("sizes") && in["sizes"].is_array())
            for (const auto& size : in["sizes"])
                if (size.is_number()) node.sizes.push_back(size.get<double>());
    } else if (kind == "group") {
        node.kind = LayoutNode::Kind::Group;
        node.extra = extra_of(in, {"kind", "id", "name", "theme", "child", "window"});
        node.name = text_of(in, "name", "Multiplex view");
        node.theme = text_of(in, "theme");
        if (in.contains("child")) {
            auto child = node_from(in["child"], depth + 1);
            if (!child) return std::nullopt;
            node.children.push_back(std::move(*child));
        }
        if (in.contains("window") && in["window"].is_object())
            node.window = window_info_from(in["window"]);
    } else {
        node.kind = LayoutNode::Kind::Unknown;
        node.raw = in;
    }
    return node;
}

inline nlohmann::json origin_json(const ClosedOrigin& origin) {
    nlohmann::json out = with_extra(origin.extra);
    out["window"] = origin.window;
    out["parent"] = origin.parent;
    out["index"] = origin.index;
    out["ancestors"] = origin.ancestors;
    out["sibling"] = origin.sibling;
    out["siblingBefore"] = origin.siblingBefore;
    if (origin.splitAxis) {
        out["splitAxis"] = *origin.splitAxis == LayoutAxis::Row ? "row" : "column";
        out["splitSizes"] = origin.splitSizes;
        out["splitIndex"] = origin.splitIndex;
    }
    out["wasFocused"] = origin.wasFocused;
    out["wasSelected"] = origin.wasSelected;
    out["how"] = origin.how;
    return out;
}

inline ClosedOrigin origin_from(const nlohmann::json& in) {
    ClosedOrigin origin;
    if (!in.is_object()) return origin;
    origin.extra = extra_of(in, {"window", "parent", "index", "ancestors", "sibling",
                                 "siblingBefore", "splitAxis", "splitSizes", "splitIndex",
                                 "wasFocused", "wasSelected", "how"});
    origin.window = text_of(in, "window");
    origin.parent = text_of(in, "parent");
    origin.index = in.value("index", std::size_t{0});
    if (in.contains("ancestors") && in["ancestors"].is_array())
        for (const auto& id : in["ancestors"])
            if (id.is_string()) origin.ancestors.push_back(id.get<std::string>());
    origin.sibling = text_of(in, "sibling");
    origin.siblingBefore = in.value("siblingBefore", true);
    if (in.contains("splitAxis") && in["splitAxis"].is_string()) {
        origin.splitAxis = in["splitAxis"].get<std::string>() == "column" ? LayoutAxis::Column
                                                                           : LayoutAxis::Row;
        if (in.contains("splitSizes") && in["splitSizes"].is_array())
            for (const auto& size : in["splitSizes"])
                if (size.is_number()) origin.splitSizes.push_back(size.get<double>());
        origin.splitIndex = in.value("splitIndex", std::size_t{0});
    }
    origin.wasFocused = in.value("wasFocused", false);
    origin.wasSelected = in.value("wasSelected", false);
    origin.how = text_of(in, "how", "tab");
    return origin;
}

}  // namespace layout_detail

[[nodiscard]] inline nlohmann::json layout_document_json(const LayoutDocument& doc) {
    using namespace layout_detail;
    nlohmann::json out = with_extra(doc.extra);
    out["version"] = doc.version;
    out["activeWindow"] = doc.activeWindow;
    out["nextId"] = doc.nextId;
    nlohmann::json sidebar = with_extra(doc.sidebar.extra);
    sidebar["collapsed"] = doc.sidebar.collapsed;
    sidebar["width"] = doc.sidebar.width;
    out["sidebar"] = std::move(sidebar);
    nlohmann::json settings = with_extra(doc.settings.extra);
    settings["maxDepth"] = doc.settings.maxDepth;
    settings["minFraction"] = doc.settings.minFraction;
    settings["duplicates"] = doc.settings.duplicates;
    out["settings"] = std::move(settings);
    out["items"] = nlohmann::json::object();
    for (const auto& [key, item] : doc.items) {
        nlohmann::json entry = with_extra(item.extra);
        entry["kind"] = item.kind;
        if (item.pinned) entry["pinned"] = true;
        if (item.preview) entry["preview"] = true;
        out["items"][key] = std::move(entry);
    }
    out["windows"] = nlohmann::json::array();
    for (const LayoutWindow& window : doc.windows) {
        nlohmann::json entry = with_extra(window.extra);
        entry["id"] = window.id;
        entry["root"] = node_json(window.root);
        entry["info"] = window_info_json(window.info);
        out["windows"].push_back(std::move(entry));
    }
    out["closed"] = nlohmann::json::array();
    for (const ClosedEntry& closed : doc.closed) {
        nlohmann::json entry = with_extra(closed.extra);
        entry["id"] = closed.id;
        entry["node"] = node_json(closed.node);
        entry["origin"] = origin_json(closed.origin);
        out["closed"].push_back(std::move(entry));
    }
    return out;
}

// Nothing when the bytes are not a document this build will keep. The caller
// decides what that means; this only refuses to invent one.
[[nodiscard]] inline std::optional<LayoutDocument> layout_document_from_json(const nlohmann::json& in) {
    using namespace layout_detail;
    if (!in.is_object() || !in.contains("windows") || !in["windows"].is_array() ||
        in["windows"].empty())
        return std::nullopt;
    LayoutDocument doc;
    doc.extra = extra_of(in, {"version", "activeWindow", "nextId", "sidebar", "settings", "items",
                              "windows", "closed"});
    doc.version = in.value("version", 1);
    doc.activeWindow = text_of(in, "activeWindow");
    doc.nextId = std::max<long long>(1, in.value("nextId", 1LL));
    if (in.contains("sidebar") && in["sidebar"].is_object()) {
        doc.sidebar.extra = extra_of(in["sidebar"], {"collapsed", "width"});
        doc.sidebar.collapsed = in["sidebar"].value("collapsed", false);
        doc.sidebar.width = in["sidebar"].value("width", 280.0);
    }
    if (in.contains("settings") && in["settings"].is_object()) {
        doc.settings.extra = extra_of(in["settings"], {"maxDepth", "minFraction", "duplicates"});
        doc.settings.maxDepth = in["settings"].value("maxDepth", 4);
        doc.settings.minFraction = in["settings"].value("minFraction", 0.1);
        doc.settings.duplicates = in["settings"].value("duplicates", false);
    }
    if (in.contains("items")) {
        if (!in["items"].is_object()) return std::nullopt;
        for (const auto& [key, value] : in["items"].items()) {
            if (!value.is_object()) return std::nullopt;
            LayoutItem item = layout_item_for(key);
            item.extra = extra_of(value, {"kind", "pinned", "preview"});
            item.kind = text_of(value, "kind", item.kind);
            item.pinned = value.value("pinned", false);
            item.preview = value.value("preview", false);
            doc.items[key] = std::move(item);
        }
    }
    for (const auto& entry : in["windows"]) {
        if (!entry.is_object() || !entry.contains("root")) return std::nullopt;
        auto root = node_from(entry["root"]);
        if (!root) return std::nullopt;
        LayoutWindow window;
        window.extra = extra_of(entry, {"id", "root", "info"});
        window.id = text_of(entry, "id");
        window.root = std::move(*root);
        if (entry.contains("info")) window.info = window_info_from(entry["info"]);
        doc.windows.push_back(std::move(window));
    }
    if (in.contains("closed")) {
        if (!in["closed"].is_array()) return std::nullopt;
        for (const auto& entry : in["closed"]) {
            if (!entry.is_object() || !entry.contains("node")) return std::nullopt;
            auto node = node_from(entry["node"]);
            if (!node) return std::nullopt;
            ClosedEntry closed;
            closed.extra = extra_of(entry, {"id", "node", "origin"});
            closed.id = text_of(entry, "id");
            closed.node = std::move(*node);
            if (entry.contains("origin")) closed.origin = origin_from(entry["origin"]);
            doc.closed.push_back(std::move(closed));
        }
    }
    normalize_document(doc);
    if (!validate_document(doc)) return std::nullopt;
    return doc;
}

// What the save writes: the document without its preview panel, because a
// glance is not somewhere the reader asked to come back to.
[[nodiscard]] inline LayoutDocument layout_document_for_save(LayoutDocument doc) {
    std::vector<std::string> previews;
    for (const auto& [key, item] : doc.items)
        if (item.preview) previews.push_back(key);
    for (const std::string& key : previews) layout_close(doc, key, "tab", false);
    normalize_document(doc);
    return doc;
}

// --- The file -------------------------------------------------------------

[[nodiscard]] inline std::filesystem::path layout_document_path(const std::string& settingsPath) {
    return std::filesystem::path(settingsPath).parent_path() / "layout-document.json";
}

struct LayoutLoad {
    std::optional<LayoutDocument> document;
    bool rejected = false;  // there was a file, and it was not a document
};

[[nodiscard]] inline LayoutLoad load_layout_document(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in.good()) return {};
    const nlohmann::json parsed = nlohmann::json::parse(in, nullptr, false);
    if (parsed.is_discarded()) return {std::nullopt, true};
    auto doc = layout_document_from_json(parsed);
    if (!doc) return {std::nullopt, true};
    return {std::move(*doc), false};
}

// Whether any window still holds a tab the reader would miss. The closed
// stack doesn't count, and neither do an empty cell or Settings standing
// alone: a backend switch rebuilds the layout around Settings, and calling
// that a layout would let the switch save straight over the conversations
// it had just closed. A kind this build can't draw counts, because it kept
// its place in the tree precisely so a later build could show it again.
[[nodiscard]] inline bool layout_has_tabs(const LayoutDocument& doc) {
    const std::function<bool(const LayoutNode&)> holds = [&](const LayoutNode& node) {
        if (node.kind == LayoutNode::Kind::Unknown) return true;
        if (node.kind == LayoutNode::Kind::Panel)
            return !node.item.empty() && !is_empty_cell(node.item) &&
                   !is_settings_tab(node.item);
        return std::any_of(node.children.begin(), node.children.end(), holds);
    };
    return std::any_of(doc.windows.begin(), doc.windows.end(),
                       [&](const LayoutWindow& window) { return holds(window.root); });
}

enum class LayoutSave {
    Saved,
    // Nothing was written, on purpose: the document in hand held no tabs
    // and the file on disk still does. This isn't a failure to retry until
    // something changes, so the caller may treat the state as settled.
    KeptSavedTabs,
    Failed,
};

// Write the document, or write nothing.
//
// An empty document may not overwrite tabs on disk unless the caller can
// say the reader emptied it. That distinction is the whole lesson of the
// December loss: attach failures never closed a tab, but an endpoint the
// saved layout wasn't tagged for replaced the document in memory with an
// empty one, and the ordinary periodic save -- then one more ordinary
// save, which refreshed the backup from the empty file -- made the loss
// permanent. The same empty shape arrives from a backend switch, from
// restore switched off, and from any future repair that reads a strip
// that isn't there back into the tree, so the guard lives at the file
// rather than at each of those callers.
//
// The backup is the last document here that held tabs. It's refreshed
// only from a file that parses and holds tabs, a save that can't make
// that copy doesn't go on to overwrite the original, and a first save
// with tabs leaves a backup behind rather than waiting for a second one.
inline LayoutSave save_layout_document_outcome(const std::filesystem::path& path,
                                               const LayoutDocument& doc,
                                               bool emptyIsReaders = false) {
    const LayoutDocument out = layout_document_for_save(doc);
    if (!validate_document(out)) return LayoutSave::Failed;
    const bool outHasTabs = layout_has_tabs(out);
    const LayoutLoad existing = load_layout_document(path);
    const bool existingHasTabs = existing.document && layout_has_tabs(*existing.document);
    // A rejected file is kept too. It may be the only copy of whatever
    // went wrong, and an empty document has nothing better to put there.
    if (!outHasTabs && !emptyIsReaders && (existingHasTabs || existing.rejected))
        return LayoutSave::KeptSavedTabs;

    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    const std::filesystem::path backup = path.string() + ".bak";
    if (existingHasTabs) {
        std::filesystem::copy_file(path, backup,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) return LayoutSave::Failed;
    }
    const std::filesystem::path temp = path.string() + ".tmp";
    {
        std::ofstream file(temp);
        if (!file.good()) return LayoutSave::Failed;
        file << layout_document_json(out).dump(2) << '\n';
        if (!file.good()) return LayoutSave::Failed;
    }
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return LayoutSave::Failed;
    }
    if (outHasTabs) {
        const LayoutLoad held = load_layout_document(backup);
        if (!held.document || !layout_has_tabs(*held.document)) {
            std::filesystem::copy_file(path, backup,
                                       std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) return LayoutSave::Failed;
        }
    }
    return LayoutSave::Saved;
}

inline bool save_layout_document(const std::filesystem::path& path, const LayoutDocument& doc,
                                 bool emptyIsReaders = false) {
    return save_layout_document_outcome(path, doc, emptyIsReaders) == LayoutSave::Saved;
}

// --- Migration ------------------------------------------------------------

// Everything the flat model persisted, in one place so the migration can be
// tested without a settings file.
struct LegacyLayout {
    std::vector<std::string> openTabs;
    std::vector<std::string> pinnedTabs;
    std::string activeTab;
    nlohmann::json tabLayout;  // the tab-groups object, when there was one
    bool splitOpen = false;
    double splitRatio = 0.5;
    std::string left;
    std::string right;
    int focusedPane = 0;
    std::vector<double> shares;  // pane shares, where a caller still has them
    std::string lastSession;
    bool sidebarCollapsed = false;
    double sidebarWidth = 280.0;
    std::optional<LayoutFrame> frame;
};

[[nodiscard]] inline LayoutDocument layout_migrate_legacy(const LegacyLayout& legacy) {
    LayoutDocument doc;
    doc.sidebar.collapsed = legacy.sidebarCollapsed;
    doc.sidebar.width = legacy.sidebarWidth;

    std::vector<std::string> open;
    for (const std::string& id : legacy.openTabs)
        if (!id.empty() && std::find(open.begin(), open.end(), id) == open.end()) open.push_back(id);
    const std::set<std::string> pinned(legacy.pinnedTabs.begin(), legacy.pinnedTabs.end());

    nlohmann::json layout = legacy.tabLayout;
    if ((!layout.is_object() || !layout.contains("groups")) && legacy.splitOpen)
        layout = legacy_split_layout(open, legacy.left, legacy.right, legacy.focusedPane);

    struct Pane {
        std::vector<std::string> tabs;
        std::set<std::string> kept;
        std::string selected;
    };
    std::vector<Pane> panes;
    std::string active = legacy.activeTab;
    LayoutAxis axis = LayoutAxis::Row;
    if (layout.is_object() && layout.contains("groups") && layout["groups"].is_array()) {
        std::set<std::string> placed;
        for (const auto& entry : layout["groups"]) {
            if (!entry.is_object() || !entry.contains("tabs") || !entry["tabs"].is_array()) continue;
            Pane pane;
            for (const auto& tab : entry["tabs"]) {
                if (!tab.is_string()) continue;
                const std::string id = tab.get<std::string>();
                // The open list is the membership: the groups record could
                // name a preview the tab list had already dropped.
                if (id.empty() || !placed.insert(id).second) continue;
                if (!open.empty() && std::find(open.begin(), open.end(), id) == open.end()) continue;
                pane.tabs.push_back(id);
            }
            if (entry.contains("kept") && entry["kept"].is_array())
                for (const auto& kept : entry["kept"])
                    if (kept.is_string()) pane.kept.insert(kept.get<std::string>());
            pane.selected = layout_detail::text_of(entry, "selected");
            if (!pane.tabs.empty()) panes.push_back(std::move(pane));
        }
        // A tab the groups record never placed still opens, in the first pane,
        // which is where the old restore put it.
        for (const std::string& id : open)
            if (!placed.count(id)) {
                if (panes.empty()) panes.push_back(Pane{});
                panes.front().tabs.push_back(id);
                placed.insert(id);
            }
        if (active.empty()) active = layout_detail::text_of(layout, "active");
        if (layout_detail::text_of(layout, "axis") == "vertical") axis = LayoutAxis::Column;
    }
    if (panes.empty()) {
        Pane pane;
        pane.tabs = open;
        if (pane.tabs.empty() && !legacy.lastSession.empty()) pane.tabs.push_back(legacy.lastSession);
        pane.selected = active;
        panes.push_back(std::move(pane));
    }

    std::vector<LayoutNode> strips;
    for (const Pane& pane : panes) {
        std::vector<LayoutNode> children;
        for (const std::string& id : pane.tabs) {
            doc.items[id] = layout_item_for(id, pinned.count(id) != 0 || pane.kept.count(id) != 0);
            children.push_back(layout_panel(doc.mint("panel"), id));
        }
        LayoutNode tabs = layout_tabs(doc.mint("tabs"), std::move(children));
        for (const LayoutNode& child : tabs.children)
            if (child.item == pane.selected) tabs.selected = child.id;
        strips.push_back(std::move(tabs));
    }

    LayoutWindow window;
    window.id = doc.mint("window");
    window.info.frame = legacy.frame;
    if (strips.size() < 2) {
        window.root = strips.empty() ? layout_tabs(doc.mint("tabs")) : std::move(strips.front());
    } else {
        std::vector<double> sizes;
        if (legacy.shares.size() == strips.size()) sizes = legacy.shares;
        else if (strips.size() == 2) {
            const double left = std::clamp(legacy.splitRatio, 0.05, 0.95);
            sizes = {left, 1.0 - left};
        }
        window.root = layout_split(doc.mint("split"), axis, std::move(strips), std::move(sizes));
    }
    doc.windows.push_back(std::move(window));
    doc.activeWindow = doc.windows.front().id;
    normalize_document(doc);
    if (!active.empty()) layout_select(doc, active);
    // The flat record could focus a pane other than the one holding its active
    // tab, and it said so explicitly. That pane is where the keyboard was.
    if (legacy.splitOpen) {
        const std::vector<LayoutPane> panes = layout_panes(*doc.live_window());
        if (legacy.focusedPane >= 0 && legacy.focusedPane < static_cast<int>(panes.size()))
            layout_focus_pane(doc, panes[static_cast<std::size_t>(legacy.focusedPane)].tabs);
    }
    return doc;
}

}  // namespace ecs::model
