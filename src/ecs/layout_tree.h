#pragma once

// The recursive layout document: what the window is, as a value.
//
// The old model was a flat list of tabs with an integer group each and one
// axis for the whole window, which is why a split down could be stored and
// never drawn, why a group could not be a tab, and why closing a pane threw
// away where it had been. This is the container the December shell stands on
// instead:
//
//   document   windows, items, sidebar state, the closed stack, settings
//   window     a root node plus its frame, sidebar choice and focused panel
//   node       panel | tabs(children, selected) | split(row|column,
//              children, fraction sizes) | group(name, theme, child, window?)
//              | unknown, kept whole
//
// A panel names an ITEM by key, and the item key is the id the tab strip has
// always used -- a session id, `new:<id>`, or a reserved surface id with its
// payload in it. That is deliberate: the strip, the loader and every scripted
// assertion already speak that vocabulary, so the tree can become the
// authority without a second identity for a conversation appearing beside it.
//
// The model is window-aware even though this client can only draw one live
// window (afterhours_gaps.md #620: sokol is single-window and the UI plugin
// has one collection and one context). Windows it cannot draw are kept,
// undrawn and unharmed, so an upstream fix does not force a rewrite here and
// a layout written by a build that has windows does not lose them by passing
// through one that has not.
//
// Canonical form, which `normalize_document` restores after every operation
// and every read: a split's children are tabs or splits, a strip's children
// are panels, groups or unknowns, a group holds tabs or a split, empty strips
// and one-child splits collapse, a split inside a split on the same axis
// flattens into it with its fractions carried across, sizes sum to one above
// the floor, and every strip selects something it holds. Bare panels get the
// strip they are drawn with. Nothing downstream has to handle a shape the
// shell cannot draw, and no operation has to remember to tidy up after
// itself.
//
// Unknown things survive. A node kind this build does not know keeps its whole
// object, an item kind it does not know keeps its word, and fields it does
// not recognize ride along in `extra` at every level, so a round trip through
// an older build is not a downgrade.
//
// Pure and header-only: no entities, no window, no files. Operations are in
// layout_ops.h, the codec and the legacy migration in layout_json.h.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../vendor/nlohmann/json.hpp"
#include "../api/chat_provider_id.h"
#include "../util/small_vector.h"
#include "surface_tabs.h"

namespace ecs::model {

// A row puts panes side by side, a column stacks them. Named for what is on
// screen rather than for the axis of the divider between them, which is where
// the old model's Horizontal/Vertical kept confusing its readers.
enum class LayoutAxis { Row, Column };

struct LayoutFrame {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    bool operator==(const LayoutFrame&) const = default;
};

struct LayoutWindowInfo {
    std::optional<LayoutFrame> frame;
    bool showsSidebar = true;
    std::string focused;  // a node id in this window
    nlohmann::json extra = nlohmann::json::object();
    bool operator==(const LayoutWindowInfo&) const = default;
};

// One thing a panel can show. `key` is the tab id; `kind` is the stored word
// for what it is, kept even when this build has no pane for it.
struct LayoutItem {
    std::string key;
    std::string kind = "session";
    bool pinned = false;
    // The one runtime preview panel. A glance is not somewhere the reader
    // asked to come back to, so the save drops it; the document in memory
    // still has to know which panel it is.
    bool preview = false;
    nlohmann::json extra = nlohmann::json::object();
    bool operator==(const LayoutItem&) const = default;
};

[[nodiscard]] inline std::string layout_kind_of(std::string_view id) {
    if (is_new_panel(id)) return "new";
    if (is_empty_cell(id)) return "emptyCell";
    if (const std::string_view word = surface_kind_word(id); !word.empty()) {
        // A known surface stores its one name, whatever spelling arrived.
        if (const auto surface = surface_named(word)) return std::string(surface_name(*surface));
        return std::string(word);
    }
    return "session";
}

[[nodiscard]] inline bool layout_kind_known(std::string_view kind) {
    if (kind == "session" || kind == "new" || kind == "emptyCell") return true;
    return surface_named(kind).has_value();
}

// Only a backend thread can be the glance. A surface is somewhere the
// reader went on purpose, and a provider chat is a conversation this Mac
// holds outright: opening one from its sidebar section has to give it a
// panel of its own, never the preview slot some other thread is sitting
// in, and no later glance gets to take that panel back. The rule lives
// with the document rather than with one click handler, because the tab
// strip, a mini cell, and a layout an older build wrote all have to
// agree about which panel a glance may reuse.
[[nodiscard]] inline bool can_hold_preview_slot(std::string_view id) {
    return !is_reserved_tab(id) && !api::chat_provider::is_id(id);
}

[[nodiscard]] inline LayoutItem layout_item_for(std::string id, bool pinned = false,
                                                bool preview = false) {
    LayoutItem item;
    item.kind = layout_kind_of(id);
    item.key = std::move(id);
    item.pinned = pinned;
    item.preview = preview && can_hold_preview_slot(item.key);
    return item;
}

struct LayoutNode {
    enum class Kind { Panel, Tabs, Split, Group, Unknown };

    Kind kind = Kind::Tabs;
    std::string id;
    std::string item;      // Panel: the item key
    std::string selected;  // Tabs: the selected child's node id
    LayoutAxis axis = LayoutAxis::Row;
    std::vector<double> sizes;  // Split: one fraction per child
    std::string name;           // Group
    std::string theme;          // Group
    std::optional<LayoutWindowInfo> window;  // Group, when it has one
    std::vector<LayoutNode> children;        // Tabs and Split; Group holds one
    nlohmann::json extra = nlohmann::json::object();
    nlohmann::json raw;  // Unknown: the whole object, as it arrived

    bool operator==(const LayoutNode&) const = default;
};

struct LayoutWindow {
    std::string id;
    LayoutNode root;
    LayoutWindowInfo info;
    nlohmann::json extra = nlohmann::json::object();
    bool operator==(const LayoutWindow&) const = default;
};

// Where a closed node came from, in enough detail to put it back. The parent
// and index are the place; the ancestors, the sibling and the enclosing
// split's axis and sizes are what let reopen rebuild a pane whose parent went
// away with it, rather than dumping the node in whichever strip is focused.
struct ClosedOrigin {
    std::string window;
    std::string parent;
    std::size_t index = 0;
    std::vector<std::string> ancestors;  // root first, parent last
    std::string sibling;
    bool siblingBefore = true;
    std::optional<LayoutAxis> splitAxis;
    std::vector<double> splitSizes;
    std::size_t splitIndex = 0;
    bool wasFocused = false;
    bool wasSelected = false;
    // "tab" for an ordinary close, "mini" for a popped-out chat whose window
    // closed: the chat goes back to the strip it was popped from, which is
    // the same origin read with a different intention.
    std::string how = "tab";
    nlohmann::json extra = nlohmann::json::object();
    bool operator==(const ClosedOrigin&) const = default;
};

struct ClosedEntry {
    std::string id;
    LayoutNode node;
    ClosedOrigin origin;
    nlohmann::json extra = nlohmann::json::object();
    bool operator==(const ClosedEntry&) const = default;
};

struct LayoutSettings {
    int maxDepth = 36;
    double minFraction = 0.1;
    bool duplicates = false;
    nlohmann::json extra = nlohmann::json::object();
    bool operator==(const LayoutSettings&) const = default;
};

struct LayoutSidebar {
    bool collapsed = false;
    double width = 280.0;
    nlohmann::json extra = nlohmann::json::object();
    bool operator==(const LayoutSidebar&) const = default;
};

inline constexpr std::size_t kMaxClosedEntries = 50;

struct LayoutDocument {
    int version = 1;
    std::vector<LayoutWindow> windows;
    std::map<std::string, LayoutItem> items;
    LayoutSidebar sidebar;
    std::vector<ClosedEntry> closed;  // oldest first, capped
    LayoutSettings settings;
    std::string activeWindow;
    long long nextId = 1;
    nlohmann::json extra = nlohmann::json::object();

    // Runtime only, never written: the tab each strip showed before the one
    // it shows now, so closing the shown tab returns to the one the reader
    // came from. The flat model had this rule and lost it on every operation,
    // because it rebuilt itself from the entities each time; a document that
    // lives as long as the window can actually keep it.
    std::map<std::string, std::string> previousSelection;

    [[nodiscard]] std::string mint(std::string_view prefix) {
        return std::string(prefix) + "-" + std::to_string(nextId++);
    }

    [[nodiscard]] LayoutWindow* window(std::string_view id) {
        for (LayoutWindow& w : windows)
            if (w.id == id) return &w;
        return nullptr;
    }
    [[nodiscard]] const LayoutWindow* window(std::string_view id) const {
        for (const LayoutWindow& w : windows)
            if (w.id == id) return &w;
        return nullptr;
    }
    // The window this client draws. Every other window in the document is
    // real and preserved; it just has nowhere to be drawn yet (#620).
    [[nodiscard]] LayoutWindow* live_window() {
        if (LayoutWindow* w = window(activeWindow)) return w;
        return windows.empty() ? nullptr : &windows.front();
    }
    [[nodiscard]] const LayoutWindow* live_window() const {
        if (const LayoutWindow* w = window(activeWindow)) return w;
        return windows.empty() ? nullptr : &windows.front();
    }
    [[nodiscard]] const LayoutItem* item(std::string_view key) const {
        const auto it = items.find(std::string(key));
        return it == items.end() ? nullptr : &it->second;
    }
};

// --- Building nodes -------------------------------------------------------

[[nodiscard]] inline LayoutNode layout_panel(std::string id, std::string item) {
    LayoutNode node;
    node.kind = LayoutNode::Kind::Panel;
    node.id = std::move(id);
    node.item = std::move(item);
    return node;
}

[[nodiscard]] inline LayoutNode layout_tabs(std::string id, std::vector<LayoutNode> children = {}) {
    LayoutNode node;
    node.kind = LayoutNode::Kind::Tabs;
    node.id = std::move(id);
    node.children = std::move(children);
    if (!node.children.empty()) node.selected = node.children.front().id;
    return node;
}

[[nodiscard]] inline LayoutNode layout_split(std::string id, LayoutAxis axis,
                                             std::vector<LayoutNode> children,
                                             std::vector<double> sizes = {}) {
    LayoutNode node;
    node.kind = LayoutNode::Kind::Split;
    node.id = std::move(id);
    node.axis = axis;
    node.children = std::move(children);
    node.sizes = std::move(sizes);
    return node;
}

[[nodiscard]] inline LayoutNode layout_group(std::string id, std::string name, LayoutNode child) {
    LayoutNode node;
    node.kind = LayoutNode::Kind::Group;
    node.id = std::move(id);
    node.name = name.empty() ? std::string("Multiplex view") : std::move(name);
    node.children.push_back(std::move(child));
    return node;
}

// The tab id a strip child carries. A panel's is its item key; a group and an
// unknown name their node, so both are ordinary tabs to everything that only
// knows about tabs -- they close, drag and restore without a special case.
[[nodiscard]] inline std::string layout_tab_id(const LayoutNode& node) {
    switch (node.kind) {
        case LayoutNode::Kind::Panel: return node.item;
        case LayoutNode::Kind::Group: return std::string(kGroupTabPrefix) + node.id;
        case LayoutNode::Kind::Unknown: return std::string(kUnknownNodePrefix) + node.id;
        case LayoutNode::Kind::Tabs:
        case LayoutNode::Kind::Split: return {};
    }
    return {};
}

// --- Walking --------------------------------------------------------------

template <typename Node>
[[nodiscard]] Node* layout_find(Node& node, std::string_view id) {
    if (id.empty()) return nullptr;
    if (node.id == id) return &node;
    for (auto& child : node.children)
        if (Node* hit = layout_find(child, id)) return hit;
    return nullptr;
}

template <typename Node>
[[nodiscard]] Node* layout_parent_of(Node& node, std::string_view id) {
    for (auto& child : node.children) {
        if (child.id == id) return &node;
        if (Node* hit = layout_parent_of(child, id)) return hit;
    }
    return nullptr;
}

inline void layout_collect(const LayoutNode& node, LayoutNode::Kind kind,
                           std::vector<const LayoutNode*>& out) {
    if (node.kind == kind) out.push_back(&node);
    for (const LayoutNode& child : node.children) layout_collect(child, kind, out);
}

[[nodiscard]] inline std::vector<const LayoutNode*> layout_nodes_of(const LayoutNode& node,
                                                                      LayoutNode::Kind kind) {
    std::vector<const LayoutNode*> out;
    layout_collect(node, kind, out);
    return out;
}

// The strips a window shows, in reading order. A group is a tab in a strip,
// so the strips inside it are not panes of this window -- they are panes of
// the mini window the group draws when it is selected.
using LayoutLeaves = hanabi::SmallVector<const LayoutNode*, 8>;

inline void layout_collect_leaves(const LayoutNode& node, LayoutLeaves& out) {
    if (node.kind == LayoutNode::Kind::Tabs) {
        out.push_back(&node);
        return;
    }
    if (node.kind == LayoutNode::Kind::Split)
        for (const LayoutNode& child : node.children) layout_collect_leaves(child, out);
}

[[nodiscard]] inline LayoutLeaves layout_leaves(const LayoutNode& root) {
    LayoutLeaves out;
    layout_collect_leaves(root, out);
    if (out.empty() && root.kind != LayoutNode::Kind::Split) out.push_back(&root);
    return out;
}

[[nodiscard]] inline const LayoutNode* layout_selected_child(const LayoutNode& tabs) {
    for (const LayoutNode& child : tabs.children)
        if (child.id == tabs.selected) return &child;
    return tabs.children.empty() ? nullptr : &tabs.children.front();
}

// How deep a subtree goes. A strip is where panes end, so it adds nothing; a
// split adds one and a group adds one for the mini window inside its strip.
// Four, the document's limit, is therefore four splits deep, and a 2x2 grid
// in a group in a split still fits.
[[nodiscard]] inline int layout_depth(const LayoutNode& node) {
    switch (node.kind) {
        case LayoutNode::Kind::Panel:
        case LayoutNode::Kind::Unknown: return 0;
        case LayoutNode::Kind::Tabs: {
            int deepest = 0;
            for (const LayoutNode& child : node.children)
                deepest = std::max(deepest, layout_depth(child));
            return deepest;
        }
        case LayoutNode::Kind::Split: {
            int deepest = 0;
            for (const LayoutNode& child : node.children)
                deepest = std::max(deepest, layout_depth(child));
            return 1 + deepest;
        }
        case LayoutNode::Kind::Group:
            return node.children.empty() ? 1 : 1 + layout_depth(node.children.front());
    }
    return 0;
}

[[nodiscard]] inline bool layout_contains_item(const LayoutNode& node, std::string_view key) {
    if (node.kind == LayoutNode::Kind::Panel) return node.item == key;
    for (const LayoutNode& child : node.children)
        if (layout_contains_item(child, key)) return true;
    return false;
}

struct LayoutPlace {
    std::string window;
    std::string node;    // the panel, group or unknown
    std::string parent;  // the strip holding it, when one does
    std::size_t index = 0;
    bool found = false;
};

// Where a tab id sits in the document, windows and groups included.
[[nodiscard]] inline LayoutPlace layout_place_of(const LayoutDocument& doc, std::string_view tabId) {
    const std::function<bool(const LayoutNode&, const LayoutNode*, LayoutPlace&)> walk =
        [&](const LayoutNode& node, const LayoutNode* parent, LayoutPlace& out) -> bool {
        if (layout_tab_id(node) == tabId && !tabId.empty()) {
            out.node = node.id;
            if (parent != nullptr) {
                out.parent = parent->id;
                for (std::size_t i = 0; i < parent->children.size(); ++i)
                    if (parent->children[i].id == node.id) out.index = i;
            }
            out.found = true;
            return true;
        }
        for (const LayoutNode& child : node.children)
            if (walk(child, &node, out)) return true;
        return false;
    };
    for (const LayoutWindow& w : doc.windows) {
        LayoutPlace out;
        out.window = w.id;
        if (walk(w.root, nullptr, out)) return out;
    }
    return {};
}

// The node ids from the root down to `id`, root first and `id` last. Empty
// when the node is not in this tree.
inline bool layout_path_into(const LayoutNode& node, std::string_view id,
                             std::vector<std::string>& out) {
    out.push_back(node.id);
    if (node.id == id) return true;
    for (const LayoutNode& child : node.children)
        if (layout_path_into(child, id, out)) return true;
    out.pop_back();
    return false;
}

[[nodiscard]] inline std::vector<std::string> layout_path(const LayoutNode& root,
                                                            std::string_view id) {
    std::vector<std::string> out;
    if (!layout_path_into(root, id, out)) out.clear();
    return out;
}

// Each visible strip's share of the window, which is what a flat renderer and
// a divider drag both speak. A column inside a row contributes its strips'
// shares of the row, so the numbers stay meaningful before the renderer can
// stack anything.
using LayoutShares = hanabi::SmallVector<double, 8>;

inline void layout_shares_in_order(const LayoutNode& node, double share,
                                   LayoutShares& out) {
    if (node.kind == LayoutNode::Kind::Tabs) {
        out.push_back(share);
        return;
    }
    if (node.kind != LayoutNode::Kind::Split) return;
    for (std::size_t i = 0; i < node.children.size(); ++i) {
        const double part = i < node.sizes.size() ? node.sizes[i] : 0.0;
        layout_shares_in_order(node.children[i], share * part, out);
    }
}

[[nodiscard]] inline LayoutShares layout_leaf_shares(const LayoutNode& root) {
    // The leaves' own order, so no map keyed by id has to reunite them.
    LayoutShares out;
    layout_shares_in_order(root, 1.0, out);
    if (out.empty() && root.kind != LayoutNode::Kind::Split)
        out.push_back(0.0);
    double total = 0.0;
    for (double share : out) total += share;
    if (!(total > 0.0) || !std::isfinite(total)) {
        LayoutShares even;
        for (std::size_t i = 0; i < out.size(); ++i)
            even.push_back(1.0 / static_cast<double>(out.size()));
        return even;
    }
    for (double& share : out) share /= total;
    return out;
}

// One visible pane, flattened for a renderer that draws panes in a row. This
// is a projection, not a second model: it is rebuilt from the tree whenever
// anyone asks, and nothing writes back into it.
struct LayoutPane {
    std::string tabs;
    hanabi::SmallVector<std::string, 8> tabIds;
    hanabi::SmallVector<std::string, 8> nodeIds;
    std::string selected;
    double share = 1.0;
};

using LayoutPanes = hanabi::SmallVector<LayoutPane, 4>;

[[nodiscard]] inline LayoutPanes layout_panes(const LayoutWindow& window) {
    const LayoutLeaves leaves = layout_leaves(window.root);
    const LayoutShares shares = layout_leaf_shares(window.root);
    LayoutPanes out;
    for (std::size_t i = 0; i < leaves.size(); ++i) {
        LayoutPane pane;
        pane.tabs = leaves[i]->id;
        pane.share = i < shares.size() ? shares[i] : 1.0;
        for (const LayoutNode& child : leaves[i]->children) {
            pane.tabIds.push_back(layout_tab_id(child));
            pane.nodeIds.push_back(child.id);
        }
        if (const LayoutNode* shown = layout_selected_child(*leaves[i]))
            pane.selected = layout_tab_id(*shown);
        out.push_back(std::move(pane));
    }
    return out;
}

// Which visible pane holds the focused node. A panel inside a group focuses
// the pane whose strip holds the group, which is the pane the reader is in.
[[nodiscard]] inline std::size_t layout_focused_pane(const LayoutWindow& window) {
    const LayoutPanes panes = layout_panes(window);
    const std::vector<std::string> path = layout_path(window.root, window.info.focused);
    for (std::size_t i = 0; i < panes.size(); ++i)
        if (std::find(path.begin(), path.end(), panes[i].tabs) != path.end()) return i;
    return 0;
}

// --- Normalizing ----------------------------------------------------------

[[nodiscard]] inline std::vector<double> layout_even_sizes(std::size_t count) {
    return std::vector<double>(count, count == 0 ? 0.0 : 1.0 / static_cast<double>(count));
}

// Fractions that sum to one, each at or above the floor where the floor fits.
// Ten panes at a tenth each is the last case that fits; past it the children
// share equally rather than some of them vanishing.
[[nodiscard]] inline std::vector<double> layout_normalized_sizes(std::vector<double> sizes,
                                                                   std::size_t count,
                                                                   double minFraction) {
    if (count == 0) return {};
    if (sizes.size() != count) return layout_even_sizes(count);
    double total = 0.0;
    for (double size : sizes) {
        if (!(size > 0.0) || !std::isfinite(size)) return layout_even_sizes(count);
        total += size;
    }
    for (double& size : sizes) size /= total;
    const double floor = std::clamp(minFraction, 0.0, 0.5);
    if (floor * static_cast<double>(count) >= 1.0) return layout_even_sizes(count);
    // Raise the ones under the floor and take the difference from the ones
    // with room, in proportion. One pass is enough because the givers keep
    // their own floor out of the pool they give from.
    double owed = 0.0;
    double room = 0.0;
    for (double size : sizes) {
        if (size < floor) owed += floor - size;
        else room += size - floor;
    }
    if (owed > 0.0 && room > 0.0) {
        for (double& size : sizes)
            size = size < floor ? floor : size - (size - floor) * (owed / room);
    }
    total = 0.0;
    for (double size : sizes) total += size;
    for (double& size : sizes) size /= total;
    return sizes;
}

namespace layout_detail {

inline bool is_strip_child(LayoutNode::Kind kind) {
    return kind == LayoutNode::Kind::Panel || kind == LayoutNode::Kind::Group ||
           kind == LayoutNode::Kind::Unknown;
}

// Canonical form for one subtree, in place. `seen` carries the item keys and
// node ids already placed in the document, so a duplicate or a repeated id is
// settled here rather than by every caller.
inline void normalize_node(LayoutDocument& doc, LayoutNode& node, std::set<std::string>& nodeIds,
                           std::set<std::string>& itemKeys, bool keepDuplicates) {
    if (node.id.empty() || !nodeIds.insert(node.id).second) {
        node.id = doc.mint("node");
        nodeIds.insert(node.id);
    }
    switch (node.kind) {
        case LayoutNode::Kind::Panel:
        case LayoutNode::Kind::Unknown:
            node.children.clear();
            node.sizes.clear();
            return;
        case LayoutNode::Kind::Group: {
            if (node.children.empty()) node.children.push_back(layout_tabs(doc.mint("tabs")));
            node.children.resize(1);
            if (is_strip_child(node.children.front().kind)) {
                LayoutNode child = std::move(node.children.front());
                node.children.front() = layout_tabs(doc.mint("tabs"), {std::move(child)});
            }
            normalize_node(doc, node.children.front(), nodeIds, itemKeys, keepDuplicates);
            if (node.name.empty()) node.name = "Multiplex view";
            return;
        }
        case LayoutNode::Kind::Tabs: {
            std::vector<LayoutNode> children;
            for (LayoutNode& child : node.children) {
                if (child.kind == LayoutNode::Kind::Tabs) {
                    // A strip inside a strip is one strip.
                    for (LayoutNode& inner : child.children) children.push_back(std::move(inner));
                } else if (child.kind == LayoutNode::Kind::Split) {
                    // A split can only be a tab as a group, which is what a
                    // Multiplex is.
                    children.push_back(layout_group(doc.mint("group"), "", std::move(child)));
                } else {
                    children.push_back(std::move(child));
                }
            }
            node.children = std::move(children);
            for (LayoutNode& child : node.children)
                normalize_node(doc, child, nodeIds, itemKeys, keepDuplicates);
            std::erase_if(node.children, [&](const LayoutNode& child) {
                if (child.kind == LayoutNode::Kind::Group)
                    return child.children.empty() ||
                           (child.children.front().kind == LayoutNode::Kind::Tabs &&
                            child.children.front().children.empty());
                if (child.kind != LayoutNode::Kind::Panel) return false;
                if (child.item.empty()) return true;
                if (keepDuplicates) return false;
                return !itemKeys.insert(child.item).second;
            });
            const bool selects = std::any_of(node.children.begin(), node.children.end(),
                                             [&](const LayoutNode& c) { return c.id == node.selected; });
            if (!selects) node.selected = node.children.empty() ? std::string() : node.children.front().id;
            return;
        }
        case LayoutNode::Kind::Split: {
            for (LayoutNode& child : node.children) {
                if (is_strip_child(child.kind)) {
                    LayoutNode bare = std::move(child);
                    child = layout_tabs(doc.mint("tabs"), {std::move(bare)});
                }
                normalize_node(doc, child, nodeIds, itemKeys, keepDuplicates);
            }
            std::vector<LayoutNode> children;
            std::vector<double> sizes;
            const std::vector<double> given =
                layout_normalized_sizes(node.sizes, node.children.size(), 0.0);
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                LayoutNode& child = node.children[i];
                const double share = i < given.size() ? given[i] : 0.0;
                if (child.kind == LayoutNode::Kind::Tabs && child.children.empty()) continue;
                if (child.kind == LayoutNode::Kind::Split && child.children.empty()) continue;
                if (child.kind == LayoutNode::Kind::Split && child.axis == node.axis) {
                    // Same axis, so it was never a nesting a reader could see.
                    // Its fractions come across scaled by the share it held.
                    for (std::size_t k = 0; k < child.children.size(); ++k) {
                        sizes.push_back(share * (k < child.sizes.size() ? child.sizes[k] : 0.0));
                        children.push_back(std::move(child.children[k]));
                    }
                    continue;
                }
                sizes.push_back(share);
                children.push_back(std::move(child));
            }
            node.children = std::move(children);
            node.sizes = layout_normalized_sizes(sizes, node.children.size(), doc.settings.minFraction);
            if (node.children.size() == 1) {
                LayoutNode only = std::move(node.children.front());
                node = std::move(only);
            }
            return;
        }
    }
}

inline void collect_items(const LayoutNode& node, std::set<std::string>& out) {
    if (node.kind == LayoutNode::Kind::Panel) out.insert(node.item);
    for (const LayoutNode& child : node.children) collect_items(child, out);
}

}  // namespace layout_detail

inline void normalize_document(LayoutDocument& doc) {
    doc.settings.maxDepth = std::clamp(doc.settings.maxDepth, 1, 36);
    doc.settings.minFraction = std::clamp(doc.settings.minFraction, 0.0, 0.5);
    if (doc.windows.empty()) {
        LayoutWindow window;
        window.id = doc.mint("window");
        window.root = layout_tabs(doc.mint("tabs"));
        doc.windows.push_back(std::move(window));
    }
    std::set<std::string> nodeIds;
    std::set<std::string> itemKeys;
    std::set<std::string> windowIds;
    for (LayoutWindow& window : doc.windows) {
        if (window.id.empty() || !windowIds.insert(window.id).second) {
            window.id = doc.mint("window");
            windowIds.insert(window.id);
        }
        if (layout_detail::is_strip_child(window.root.kind)) {
            LayoutNode bare = std::move(window.root);
            window.root = layout_tabs(doc.mint("tabs"), {std::move(bare)});
        }
        layout_detail::normalize_node(doc, window.root, nodeIds, itemKeys, doc.settings.duplicates);
        if (window.root.kind == LayoutNode::Kind::Split && window.root.children.empty())
            window.root = layout_tabs(doc.mint("tabs"));
        if (layout_find(window.root, window.info.focused) == nullptr) {
            window.info.focused.clear();
            for (const LayoutNode* leaf : layout_leaves(window.root))
                if (const LayoutNode* shown = layout_selected_child(*leaf)) {
                    window.info.focused = shown->id;
                    break;
                }
        }
    }
    if (doc.window(doc.activeWindow) == nullptr) doc.activeWindow = doc.windows.front().id;

    // Closed entries normalize on their own: a node that was a tab stays a tab,
    // and its items do not count against the live tree's duplicates.
    if (doc.closed.size() > kMaxClosedEntries)
        doc.closed.erase(doc.closed.begin(),
                         doc.closed.begin() + static_cast<std::ptrdiff_t>(doc.closed.size() -
                                                                          kMaxClosedEntries));
    for (ClosedEntry& entry : doc.closed) {
        if (entry.id.empty()) entry.id = doc.mint("closed");
        std::set<std::string> own;
        layout_detail::normalize_node(doc, entry.node, nodeIds, own, true);
    }

    // Items: every panel has one, nothing else does, and at most one panel in
    // the whole document is the preview.
    std::set<std::string> referenced;
    for (const LayoutWindow& window : doc.windows) layout_detail::collect_items(window.root, referenced);
    for (const ClosedEntry& entry : doc.closed) layout_detail::collect_items(entry.node, referenced);
    std::erase_if(doc.items, [&](const auto& pair) { return !referenced.count(pair.first); });
    for (const std::string& key : referenced)
        if (!doc.items.count(key)) doc.items[key] = layout_item_for(key);
    bool previewSeen = false;
    for (auto& [key, item] : doc.items) {
        item.key = key;
        if (item.kind.empty()) item.kind = layout_kind_of(key);
        if (item.pinned || !can_hold_preview_slot(key)) item.preview = false;
        if (item.preview && previewSeen) item.preview = false;
        previewSeen = previewSeen || item.preview;
    }
    std::erase_if(doc.previousSelection,
                  [&](const auto& pair) { return !nodeIds.count(pair.first) || !nodeIds.count(pair.second); });
}

// Whether a normalized document is one this build will keep. Normalizing
// repairs shape; this refuses the things a repair would have to guess at, so
// an operation that would nest past the depth the shell draws leaves the old
// document exactly as it was.
[[nodiscard]] inline bool validate_document(const LayoutDocument& doc, std::string* why = nullptr) {
    const auto refuse = [&](const char* reason) {
        if (why != nullptr) *why = reason;
        return false;
    };
    if (doc.windows.empty()) return refuse("no windows");
    std::set<std::string> nodeIds;
    std::set<std::string> itemKeys;
    for (const LayoutWindow& window : doc.windows) {
        if (layout_depth(window.root) > doc.settings.maxDepth) return refuse("past the depth limit");
        const std::function<bool(const LayoutNode&)> walk = [&](const LayoutNode& node) {
            if (node.id.empty() || !nodeIds.insert(node.id).second) return false;
            if (node.kind == LayoutNode::Kind::Panel) {
                if (node.item.empty() || !doc.items.count(node.item)) return false;
                if (!doc.settings.duplicates && !itemKeys.insert(node.item).second) return false;
            }
            if (node.kind == LayoutNode::Kind::Split &&
                (node.children.size() < 2 || node.sizes.size() != node.children.size()))
                return false;
            if (node.kind == LayoutNode::Kind::Group && node.children.size() != 1) return false;
            if (node.kind == LayoutNode::Kind::Tabs && !node.children.empty() &&
                std::none_of(node.children.begin(), node.children.end(),
                             [&](const LayoutNode& c) { return c.id == node.selected; }))
                return false;
            for (const LayoutNode& child : node.children)
                if (!walk(child)) return false;
            return true;
        };
        if (!walk(window.root)) return refuse("a window does not hold together");
    }
    return true;
}

// A document with one empty window: the home a first launch seeds, and the
// shape everything else starts from.
[[nodiscard]] inline LayoutDocument empty_layout_document() {
    LayoutDocument doc;
    normalize_document(doc);
    return doc;
}

// A window frame brought back onto a display. A frame that still overlaps one
// keeps its place and loses only the part that hangs off; a frame on a display
// that is gone lands on the first display at a size that fits it, because a
// window nobody can reach is worse than a window that moved.
[[nodiscard]] inline LayoutFrame clamp_layout_frame(LayoutFrame frame,
                                                     const std::vector<LayoutFrame>& displays) {
    if (displays.empty()) return frame;
    const LayoutFrame* home = nullptr;
    double best = 0.0;
    for (const LayoutFrame& display : displays) {
        const double w = std::min(frame.x + frame.width, display.x + display.width) -
                         std::max(frame.x, display.x);
        const double h = std::min(frame.y + frame.height, display.y + display.height) -
                         std::max(frame.y, display.y);
        const double overlap = std::max(0.0, w) * std::max(0.0, h);
        if (overlap > best) {
            best = overlap;
            home = &display;
        }
    }
    const LayoutFrame& display = home != nullptr ? *home : displays.front();
    frame.width = std::clamp(frame.width, 1.0, display.width);
    frame.height = std::clamp(frame.height, 1.0, display.height);
    frame.x = std::clamp(frame.x, display.x, display.x + display.width - frame.width);
    frame.y = std::clamp(frame.y, display.y, display.y + display.height - frame.height);
    return frame;
}

}  // namespace ecs::model
