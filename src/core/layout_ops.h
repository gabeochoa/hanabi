#pragma once

// Every change to the layout document, through one door.
//
// An operation takes the document by reference and answers whether it
// happened. Inside, `layout_apply` works on a copy, normalizes it, and only
// puts it back when it validates -- so a split past the depth the shell draws,
// a drop onto a pane that went away, or a reopen whose place makes no sense
// leaves the document exactly as it was, rather than half-changed. That is
// the reference's rule and it is the reason the operations below can be
// written as the happy path with early refusals.
//
// The vocabulary is the one the shell speaks: tab ids for the things a reader
// drags and closes, node ids for panes and splits, window ids where a window
// matters. Nothing here knows about entities or pixels, except the fractions a
// divider drag hands over.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "layout_tree.h"

namespace ecs::model {

enum class LayoutDirection { Left, Right, Up, Down };

[[nodiscard]] inline LayoutAxis layout_axis_of(LayoutDirection direction) {
    return direction == LayoutDirection::Left || direction == LayoutDirection::Right
               ? LayoutAxis::Row
               : LayoutAxis::Column;
}
[[nodiscard]] inline bool layout_after(LayoutDirection direction) {
    return direction == LayoutDirection::Right || direction == LayoutDirection::Down;
}

// The one door. `change` answers false to refuse; a change that produces a
// document this build will not keep is refused here instead.
template <typename Change>
bool layout_apply(LayoutDocument& doc, Change&& change) {
    LayoutDocument candidate = doc;
    normalize_document(candidate);
    if (!change(candidate)) return false;
    normalize_document(candidate);
    if (!validate_document(candidate)) return false;
    doc = std::move(candidate);
    return true;
}

namespace layout_detail {

inline LayoutWindow* window_or_live(LayoutDocument& doc, std::string_view id) {
    return id.empty() ? doc.live_window() : doc.window(id);
}

struct Found {
    LayoutWindow* window = nullptr;
    LayoutNode* node = nullptr;
    LayoutNode* parent = nullptr;
    std::size_t index = 0;
};

inline Found find_node(LayoutDocument& doc, std::string_view id) {
    for (LayoutWindow& window : doc.windows) {
        LayoutNode* node = layout_find(window.root, id);
        if (node == nullptr) continue;
        Found out;
        out.window = &window;
        out.node = node;
        out.parent = layout_parent_of(window.root, id);
        if (out.parent != nullptr)
            for (std::size_t i = 0; i < out.parent->children.size(); ++i)
                if (out.parent->children[i].id == id) out.index = i;
        return out;
    }
    return {};
}

inline Found find_tab(LayoutDocument& doc, std::string_view tabId) {
    const LayoutPlace place = layout_place_of(doc, tabId);
    if (!place.found) return {};
    return find_node(doc, place.node);
}

// Point every strip on the way to a node at the child that leads to it, so a
// panel inside a group selects both the group's strip and the strip holding
// the group. The strip remembers what it showed before.
inline void select_path(LayoutDocument& doc, LayoutWindow& window, std::string_view nodeId) {
    const std::vector<std::string> path = layout_path(window.root, nodeId);
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
        LayoutNode* node = layout_find(window.root, path[i]);
        if (node == nullptr || node->kind != LayoutNode::Kind::Tabs) continue;
        if (node->selected != path[i + 1]) {
            if (!node->selected.empty()) doc.previousSelection[node->id] = node->selected;
            node->selected = path[i + 1];
        }
    }
}

inline void focus_node(LayoutDocument& doc, LayoutWindow& window, const std::string& nodeId) {
    select_path(doc, window, nodeId);
    window.info.focused = nodeId;
    doc.activeWindow = window.id;
}

// What a strip shows when the tab it was showing leaves: the one the reader
// came from, else the neighbour that took its place.
inline void pick_replacement(LayoutDocument& doc, LayoutNode& tabs, std::size_t removedAt) {
    if (tabs.children.empty()) {
        tabs.selected.clear();
        return;
    }
    const auto previous = doc.previousSelection.find(tabs.id);
    if (previous != doc.previousSelection.end())
        for (const LayoutNode& child : tabs.children)
            if (child.id == previous->second) {
                tabs.selected = child.id;
                return;
            }
    tabs.selected = tabs.children[std::min(removedAt, tabs.children.size() - 1)].id;
}

inline std::optional<LayoutNode> detach(LayoutDocument& doc, const Found& found) {
    if (found.node == nullptr || found.parent == nullptr) return std::nullopt;
    LayoutNode node = std::move(found.parent->children[found.index]);
    const bool wasSelected = found.parent->selected == node.id;
    found.parent->children.erase(found.parent->children.begin() +
                                 static_cast<std::ptrdiff_t>(found.index));
    if (found.index < found.parent->sizes.size())
        found.parent->sizes.erase(found.parent->sizes.begin() +
                                  static_cast<std::ptrdiff_t>(found.index));
    if (found.parent->kind == LayoutNode::Kind::Tabs && wasSelected)
        pick_replacement(doc, *found.parent, found.index);
    doc.previousSelection.erase(node.id);
    return node;
}

inline bool replace_node(LayoutWindow& window, std::string_view id, LayoutNode replacement) {
    if (window.root.id == id) {
        window.root = std::move(replacement);
        return true;
    }
    LayoutNode* parent = layout_parent_of(window.root, id);
    if (parent == nullptr) return false;
    for (LayoutNode& child : parent->children)
        if (child.id == id) {
            child = std::move(replacement);
            return true;
        }
    return false;
}

// Where a tab lands in a strip when nobody named a place: a pinned tab joins
// the pinned run at the front, everything else goes to the end.
inline std::size_t insertion_point(const LayoutDocument& doc, const LayoutNode& tabs,
                                   const LayoutNode& node) {
    const LayoutItem* item = node.kind == LayoutNode::Kind::Panel ? doc.item(node.item) : nullptr;
    if (item == nullptr || !item->pinned) return tabs.children.size();
    std::size_t at = 0;
    while (at < tabs.children.size()) {
        const LayoutNode& child = tabs.children[at];
        const LayoutItem* other = child.kind == LayoutNode::Kind::Panel ? doc.item(child.item) : nullptr;
        if (other == nullptr || !other->pinned) break;
        ++at;
    }
    return at;
}

inline void insert_tab(LayoutDocument& doc, LayoutNode& tabs, LayoutNode node,
                       std::optional<std::size_t> index = std::nullopt) {
    const std::size_t at = std::min(index.value_or(insertion_point(doc, tabs, node)),
                                    tabs.children.size());
    const bool wasEmpty = tabs.children.empty();
    const std::string id = node.id;
    tabs.children.insert(tabs.children.begin() + static_cast<std::ptrdiff_t>(at), std::move(node));
    if (wasEmpty) tabs.selected = id;
}

inline LayoutNode* focused_leaf(LayoutWindow& window) {
    const auto leaves = layout_leaves(window.root);
    if (leaves.empty()) return nullptr;
    return layout_find(window.root, leaves[layout_focused_pane(window)]->id);
}

inline LayoutNode* tabs_or_focused(LayoutWindow& window, std::string_view tabsId) {
    if (!tabsId.empty()) {
        LayoutNode* node = layout_find(window.root, tabsId);
        return node != nullptr && node->kind == LayoutNode::Kind::Tabs ? node : nullptr;
    }
    return focused_leaf(window);
}

// Split a pane in two, with `fresh` as the new strip's only tab.
inline bool split_pane(LayoutDocument& doc, LayoutWindow& window, const std::string& tabsId,
                       LayoutNode fresh, LayoutDirection direction, double fraction) {
    LayoutNode* tabs = layout_find(window.root, tabsId);
    if (tabs == nullptr || (tabs->kind != LayoutNode::Kind::Tabs &&
                            tabs->kind != LayoutNode::Kind::Split))
        return false;
    LayoutNode old = *tabs;
    LayoutNode made = layout_tabs(doc.mint("tabs"), {std::move(fresh)});
    const double share = std::clamp(fraction, 0.05, 0.95);
    const bool after = layout_after(direction);
    LayoutNode split = layout_split(
        doc.mint("split"), layout_axis_of(direction),
        after ? std::vector<LayoutNode>{std::move(old), std::move(made)}
              : std::vector<LayoutNode>{std::move(made), std::move(old)},
        after ? std::vector<double>{1.0 - share, share} : std::vector<double>{share, 1.0 - share});
    return replace_node(window, tabsId, std::move(split));
}

// The Multiplex a node stands in, empty when it stands in the window
// itself. This is the one question a panel split asks first: a panel in
// a Multiplex subdivides where it sits, and a panel in the window has a
// Multiplex made around it rather than the window cut in two.
inline std::string enclosing_group(LayoutWindow& window, std::string_view nodeId) {
    const std::vector<std::string> path = layout_path(window.root, nodeId);
    for (std::size_t i = path.size(); i-- > 0;) {
        const LayoutNode* node = layout_find(window.root, path[i]);
        if (node != nullptr && node->kind == LayoutNode::Kind::Group &&
            node->id != nodeId)
            return node->id;
    }
    return {};
}

// The half a lone panel splits into. It is the Multiplex grid's own
// empty cell, so it draws the dashed card with "Create new chat", takes
// a dropped tab, and saves exactly as a grid cell already did.
inline LayoutNode empty_cell_panel(LayoutDocument& doc) {
    const std::string key = std::string(kEmptyCellPrefix) + doc.mint("cell");
    doc.items[key] = layout_item_for(key);
    return layout_panel(doc.mint("panel"), key);
}

// One split between what was there and the new half, on the side and at
// the share the direction names.
inline LayoutNode split_between(LayoutDocument& doc, LayoutNode old,
                                LayoutNode fresh, LayoutDirection direction,
                                double fraction) {
    const double share = std::clamp(fraction, 0.05, 0.95);
    const bool after = layout_after(direction);
    return layout_split(
        doc.mint("split"), layout_axis_of(direction),
        after ? std::vector<LayoutNode>{std::move(old), std::move(fresh)}
              : std::vector<LayoutNode>{std::move(fresh), std::move(old)},
        after ? std::vector<double>{1.0 - share, share}
              : std::vector<double>{share, 1.0 - share});
}

// A Multiplex that a close or a move just left with one pane is that
// pane again. Without this, closing the half a split made leaves a
// mini window wrapped around one conversation forever, and the reader
// has to find Ungroup to get their tab back. Only the group the
// operation touched unwraps: a Multiplex somebody converted a tab
// into on purpose, one cell and all, is not this function's business.
inline bool unwrap_group_if_single_pane(LayoutDocument& doc,
                                        LayoutWindow& window,
                                        std::string_view groupId) {
    if (groupId.empty()) return false;
    LayoutNode* group = layout_find(window.root, groupId);
    if (group == nullptr || group->kind != LayoutNode::Kind::Group ||
        group->children.empty() ||
        layout_leaves(group->children.front()).size() != 1 ||
        group->children.front().kind != LayoutNode::Kind::Tabs)
        return false;
    LayoutNode* parent = layout_parent_of(window.root, groupId);
    if (parent == nullptr || parent->kind != LayoutNode::Kind::Tabs)
        return false;
    std::size_t at = parent->children.size();
    for (std::size_t i = 0; i < parent->children.size(); ++i)
        if (parent->children[i].id == groupId) at = i;
    if (at >= parent->children.size()) return false;
    const bool wasSelected = parent->selected == groupId;
    LayoutNode inside = std::move(group->children.front());
    parent->children.erase(parent->children.begin() +
                           static_cast<std::ptrdiff_t>(at));
    std::size_t index = at;
    for (LayoutNode& child : inside.children)
        parent->children.insert(parent->children.begin() +
                                    static_cast<std::ptrdiff_t>(index++),
                                std::move(child));
    if (wasSelected && !inside.selected.empty())
        parent->selected = inside.selected;
    if (window.info.focused == groupId) window.info.focused = inside.selected;
    doc.previousSelection.erase(std::string(groupId));
    doc.previousSelection.erase(inside.id);
    return true;
}

inline void clear_preview(LayoutDocument& doc, const LayoutNode& node) {
    if (node.kind == LayoutNode::Kind::Panel)
        if (const auto it = doc.items.find(node.item); it != doc.items.end()) it->second.preview = false;
}

}  // namespace layout_detail

// --- Opening, selecting, keeping ------------------------------------------

struct LayoutOpen {
    std::string window;  // empty: the live one
    std::string tabs;    // empty: its focused pane
    bool preview = false;
    bool pinned = false;
    bool background = false;
    std::optional<std::size_t> index;
};

// Open a tab, or show the one that is already open. The rules the flat model
// got right are the rules here: one preview in the whole document, replaced
// where it sits by the next plain open; asking for something already open is
// the second look that keeps it; surfaces, provider chats and background
// opens never spend the preview slot (can_hold_preview_slot).
inline bool layout_open(LayoutDocument& doc, const std::string& tabId, const LayoutOpen& how = {}) {
    if (tabId.empty()) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const bool preview = how.preview && !how.background && can_hold_preview_slot(tabId);
        if (const Found existing = find_tab(next, tabId); existing.node != nullptr) {
            if (!how.preview || !can_hold_preview_slot(tabId))
                clear_preview(next, *existing.node);
            if (how.pinned)
                if (const auto it = next.items.find(tabId); it != next.items.end()) it->second.pinned = true;
            if (!how.background) focus_node(next, *existing.window, existing.node->id);
            return true;
        }
        LayoutWindow* window = window_or_live(next, how.window);
        if (window == nullptr) return false;
        if (preview) {
            for (const auto& [key, item] : next.items) {
                if (!item.preview) continue;
                const Found slot = find_tab(next, key);
                if (slot.node == nullptr) break;
                // Same panel, same strip, same place in it: clicking down a
                // list is one pane changing, not tabs accumulating.
                slot.node->item = tabId;
                next.items.erase(key);
                next.items[tabId] = layout_item_for(tabId, false, true);
                focus_node(next, *slot.window, slot.node->id);
                return true;
            }
        }
        LayoutNode* tabs = tabs_or_focused(*window, how.tabs);
        if (tabs == nullptr) return false;
        next.items[tabId] = layout_item_for(tabId, how.pinned, preview);
        LayoutNode panel = layout_panel(next.mint("panel"), tabId);
        const std::string nodeId = panel.id;
        insert_tab(next, *tabs, std::move(panel), how.index);
        if (!how.background) focus_node(next, *window, nodeId);
        else if (window->info.focused.empty()) window->info.focused = nodeId;
        return true;
    });
}

inline bool layout_select(LayoutDocument& doc, std::string_view tabId) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        const layout_detail::Found found = layout_detail::find_tab(next, tabId);
        if (found.node == nullptr) return false;
        layout_detail::focus_node(next, *found.window, found.node->id);
        return true;
    });
}

inline bool layout_focus_pane(LayoutDocument& doc, std::string_view tabsId) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        const layout_detail::Found found = layout_detail::find_node(next, tabsId);
        if (found.node == nullptr || found.node->kind != LayoutNode::Kind::Tabs) return false;
        const LayoutNode* shown = layout_selected_child(*found.node);
        if (shown == nullptr) return false;
        layout_detail::focus_node(next, *found.window, shown->id);
        return true;
    });
}

inline bool layout_keep(LayoutDocument& doc, std::string_view tabId) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        const auto it = next.items.find(std::string(tabId));
        if (it == next.items.end()) return false;
        it->second.preview = false;
        return true;
    });
}

// Pinning moves a tab into its strip's pinned run and keeps it; unpinning
// leaves it just after that run, which is where the reader last saw it.
inline bool layout_set_pinned(LayoutDocument& doc, std::string_view tabId, bool pinned) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr) return false;
        const auto it = next.items.find(std::string(tabId));
        if (it == next.items.end()) return false;
        if (it->second.pinned == pinned) return true;
        LayoutNode* tabs = found.parent;
        const std::string selected = tabs->selected;
        auto node = detach(next, found);
        if (!node) return false;
        next.items[std::string(tabId)].pinned = pinned;
        if (pinned) next.items[std::string(tabId)].preview = false;
        // After the pinned run either way: pinnedness decides whether this
        // tab is part of it, not where the boundary falls.
        LayoutItem probe = next.items[std::string(tabId)];
        probe.pinned = true;
        next.items[std::string(tabId)] = probe;
        const std::size_t at = insertion_point(next, *tabs, *node);
        next.items[std::string(tabId)].pinned = pinned;
        insert_tab(next, *tabs, std::move(*node), at);
        tabs->selected = selected;
        return true;
    });
}

// What a pane is showing now, noted without an operation: a click in a pane
// and a focus chord move selections the document should remember, and copying
// the whole document to record one would be silly.
inline void layout_note_selection(LayoutDocument& doc, std::string_view tabsId,
                                  std::string_view tabId, bool focused) {
    LayoutWindow* window = doc.live_window();
    if (window == nullptr) return;
    LayoutNode* tabs = layout_find(window->root, tabsId);
    if (tabs == nullptr || tabs->kind != LayoutNode::Kind::Tabs) return;
    for (const LayoutNode& child : tabs->children) {
        if (layout_tab_id(child) != tabId) continue;
        if (tabs->selected != child.id) {
            if (!tabs->selected.empty()) doc.previousSelection[tabs->id] = tabs->selected;
            tabs->selected = child.id;
        }
        if (focused) window->info.focused = child.id;
        return;
    }
}

// --- Closing and reopening ------------------------------------------------

namespace layout_detail {

inline ClosedOrigin origin_of(LayoutDocument& doc, const Found& found, const std::string& how) {
    ClosedOrigin origin;
    origin.window = found.window->id;
    origin.parent = found.parent != nullptr ? found.parent->id : std::string();
    origin.index = found.index;
    origin.how = how;
    origin.wasFocused = found.window->info.focused == found.node->id;
    origin.wasSelected = found.parent != nullptr && found.parent->selected == found.node->id;
    const std::vector<std::string> path = layout_path(found.window->root, found.node->id);
    if (!path.empty()) origin.ancestors.assign(path.begin(), path.end() - 1);
    if (found.parent == nullptr) return origin;

    // The nearest enclosing split, and which of its children led here. The
    // sibling worth remembering for a pane is the one in that split: the next
    // pane in reading order may belong to a different column entirely, and
    // reopening beside it would put the pane somewhere the reader never had it.
    for (std::size_t i = origin.ancestors.size(); i-- > 0;) {
        LayoutNode* node = layout_find(found.window->root, origin.ancestors[i]);
        if (node == nullptr || node->kind != LayoutNode::Kind::Split) continue;
        origin.splitAxis = node->axis;
        origin.splitSizes = node->sizes;
        const std::string& towards = i + 1 < origin.ancestors.size() ? origin.ancestors[i + 1]
                                                                      : found.node->id;
        for (std::size_t k = 0; k < node->children.size(); ++k)
            if (node->children[k].id == towards) origin.splitIndex = k;
        if (found.parent->children.size() < 2 && node->children.size() > 1) {
            const std::size_t at = origin.splitIndex + 1 < node->children.size()
                                       ? origin.splitIndex + 1
                                       : origin.splitIndex - 1;
            origin.sibling = node->children[at].id;
            origin.siblingBefore = at < origin.splitIndex;
        }
        break;
    }
    if (found.parent->children.size() > 1) {
        const std::size_t at = found.index + 1 < found.parent->children.size() ? found.index + 1
                                                                                : found.index - 1;
        origin.sibling = found.parent->children[at].id;
        origin.siblingBefore = at < found.index;
    }
    (void)doc;
    return origin;
}

inline void focus_after_loss(LayoutDocument& doc, LayoutWindow& window, std::size_t oldPane,
                             const std::string& intendedTabs) {
    normalize_document(doc);
    LayoutWindow* live = doc.window(window.id);
    if (live == nullptr) return;
    if (layout_find(live->root, live->info.focused) != nullptr && !live->info.focused.empty() &&
        intendedTabs.empty())
        return;
    const auto leaves = layout_leaves(live->root);
    if (leaves.empty()) return;
    const LayoutNode* leaf = nullptr;
    for (const LayoutNode* candidate : leaves)
        if (candidate->id == intendedTabs) leaf = candidate;
    if (leaf == nullptr) leaf = leaves[std::min(oldPane, leaves.size() - 1)];
    if (const LayoutNode* shown = layout_selected_child(*leaf))
        layout_detail::focus_node(doc, *live, shown->id);
}

}  // namespace layout_detail

// Close a tab and bank it, group and all, with where it came from. A closed
// group is one entry rather than one per chat in it, because that is the
// thing the reader closed and the thing reopening should give back.
inline bool layout_close(LayoutDocument& doc, std::string_view tabId, const std::string& how = "tab",
                         bool bank = true) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr) return false;
        LayoutWindow* window = found.window;
        const std::string windowId = window->id;
        const std::string tabsId = found.parent->id;
        const std::vector<std::string> focusPath = layout_path(window->root, window->info.focused);
        const bool wasFocused =
            std::find(focusPath.begin(), focusPath.end(), found.node->id) != focusPath.end();
        // The Multiplex this tab stands in, and which of its cells: a
        // close that empties a cell owes the reader the neighbouring
        // cell, not whichever outer pane happened to be first.
        const std::string groupId = enclosing_group(*window, found.node->id);
        std::size_t oldCell = 0;
        if (LayoutNode* group = layout_find(window->root, groupId);
            group != nullptr && !group->children.empty()) {
            const auto cells = layout_leaves(group->children.front());
            for (std::size_t i = 0; i < cells.size(); ++i)
                if (cells[i]->id == tabsId) oldCell = i;
        }
        std::size_t oldPane = 0;
        const std::vector<std::string> path =
            layout_path(window->root, found.node->id);
        const auto leaves = layout_leaves(window->root);
        for (std::size_t i = 0; i < leaves.size(); ++i)
            if (std::find(path.begin(), path.end(), leaves[i]->id) != path.end())
                oldPane = i;
        ClosedOrigin origin = origin_of(next, found, how);
        auto node = detach(next, found);
        if (!node) return false;
        clear_preview(next, *node);
        if (bank) {
            ClosedEntry entry;
            entry.id = next.mint("closed");
            entry.node = std::move(*node);
            entry.origin = std::move(origin);
            next.closed.push_back(std::move(entry));
        }
        normalize_document(next);
        LayoutWindow* live = next.window(windowId);
        if (live == nullptr) return true;
        // Down to one pane, the Multiplex gives its tab back.
        unwrap_group_if_single_pane(next, *live, groupId);
        if (!wasFocused) return true;
        // The strip itself while it lives, the cell that took the closed
        // cell's place while its Multiplex does, and only then the outer
        // pane the reader was standing in.
        if (LayoutNode* tabs = layout_find(live->root, tabsId);
            tabs != nullptr && tabs->kind == LayoutNode::Kind::Tabs &&
            !tabs->children.empty()) {
            if (const LayoutNode* shown = layout_selected_child(*tabs))
                focus_node(next, *live, shown->id);
            return true;
        }
        if (LayoutNode* group = layout_find(live->root, groupId);
            group != nullptr && group->kind == LayoutNode::Kind::Group &&
            !group->children.empty()) {
            const auto cells = layout_leaves(group->children.front());
            if (!cells.empty())
                if (const LayoutNode* shown = layout_selected_child(
                        *cells[std::min(oldCell, cells.size() - 1)])) {
                    focus_node(next, *live, shown->id);
                    return true;
                }
        }
        focus_after_loss(next, *live, oldPane, tabsId);
        return true;
    });
}

// Put a closed node back where it came from, as nearly as the document still
// allows: its strip if the strip lives, beside the pane it sat beside if the
// pane went with it, in its sibling's strip, under a surviving ancestor, and
// only then in the focused pane. Every step down that list is a place the
// reader would recognize.
inline bool layout_reopen(LayoutDocument& doc, std::string_view entryId = {},
                          std::string* reopenedTab = nullptr) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        if (next.closed.empty()) return false;
        std::size_t at = next.closed.size() - 1;
        if (!entryId.empty()) {
            const auto it = std::find_if(next.closed.begin(), next.closed.end(),
                                         [&](const ClosedEntry& e) { return e.id == entryId; });
            if (it == next.closed.end()) return false;
            at = static_cast<std::size_t>(it - next.closed.begin());
        }
        ClosedEntry entry = std::move(next.closed[at]);
        next.closed.erase(next.closed.begin() + static_cast<std::ptrdiff_t>(at));

        // Something in it is open again already: show that instead of making
        // a second copy of a conversation.
        std::set<std::string> items;
        collect_items(entry.node, items);
        for (const std::string& key : items)
            if (const Found live = find_tab(next, key); live.node != nullptr) {
                focus_node(next, *live.window, live.node->id);
                if (reopenedTab != nullptr) *reopenedTab = key;
                return true;
            }

        if (entry.origin.how == "window") {
            LayoutWindow made;
            made.id = next.mint("window");
            made.root = std::move(entry.node);
            if (reopenedTab != nullptr && !layout_panes(made).empty())
                *reopenedTab = layout_panes(made).front().selected;
            next.windows.push_back(std::move(made));
            next.activeWindow = next.windows.back().id;
            return true;
        }
        LayoutWindow* window = next.window(entry.origin.window);
        if (window == nullptr) window = next.live_window();
        if (window == nullptr) return false;
        LayoutNode node = std::move(entry.node);
        const std::string nodeId = node.id;
        if (reopenedTab != nullptr) *reopenedTab = layout_tab_id(node);

        const auto place_in = [&](LayoutNode* tabs, std::optional<std::size_t> index) {
            insert_tab(next, *tabs, std::move(node), index);
            focus_node(next, *window, nodeId);
            return true;
        };
        if (LayoutNode* tabs = layout_find(window->root, entry.origin.parent);
            tabs != nullptr && tabs->kind == LayoutNode::Kind::Tabs)
            return place_in(tabs, entry.origin.index);

        LayoutNode* sibling = layout_find(window->root, entry.origin.sibling);
        if (sibling != nullptr &&
            (sibling->kind == LayoutNode::Kind::Tabs || sibling->kind == LayoutNode::Kind::Split) &&
            entry.origin.splitAxis) {
            // The pane itself closed. Rebuild it beside the pane it sat
            // beside, on the axis it sat on, at the share it held.
            const double share = entry.origin.splitIndex < entry.origin.splitSizes.size()
                                     ? entry.origin.splitSizes[entry.origin.splitIndex]
                                     : 0.5;
            const bool after = entry.origin.siblingBefore;
            const LayoutDirection direction = *entry.origin.splitAxis == LayoutAxis::Row
                                                  ? (after ? LayoutDirection::Right : LayoutDirection::Left)
                                                  : (after ? LayoutDirection::Down : LayoutDirection::Up);
            if (split_pane(next, *window, sibling->id, std::move(node), direction,
                           std::clamp(share, 0.1, 0.9))) {
                focus_node(next, *window, nodeId);
                return true;
            }
            return false;
        }
        if (sibling != nullptr) {
            if (LayoutNode* tabs = layout_parent_of(window->root, sibling->id);
                tabs != nullptr && tabs->kind == LayoutNode::Kind::Tabs) {
                std::size_t index = tabs->children.size();
                for (std::size_t i = 0; i < tabs->children.size(); ++i)
                    if (tabs->children[i].id == sibling->id)
                        index = entry.origin.siblingBefore ? i + 1 : i;
                return place_in(tabs, index);
            }
        }
        for (std::size_t i = entry.origin.ancestors.size(); i-- > 0;) {
            LayoutNode* ancestor = layout_find(window->root, entry.origin.ancestors[i]);
            if (ancestor == nullptr) continue;
            if (ancestor->kind == LayoutNode::Kind::Tabs) return place_in(ancestor, std::nullopt);
            if (ancestor->kind == LayoutNode::Kind::Split) {
                ancestor->children.push_back(layout_tabs(next.mint("tabs"), {std::move(node)}));
                ancestor->sizes.clear();
                focus_node(next, *window, nodeId);
                return true;
            }
        }
        LayoutNode* tabs = focused_leaf(*window);
        if (tabs == nullptr) return false;
        return place_in(tabs, std::nullopt);
    });
}

// --- Splitting, moving, merging -------------------------------------------

// The tree primitive: split a tab off its own strip into a pane of the
// tree the strip stands in. Restored layouts, the demo shapes and the
// model's own tests speak this; the reader's split is
// layout_split_panel below, which is the only one a chord, a menu row,
// a header button or a drop may reach.
inline bool layout_split(LayoutDocument& doc, std::string_view tabId, LayoutDirection direction,
                         double fraction = 0.5) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr || found.parent->children.size() < 2)
            return false;
        LayoutWindow* window = found.window;
        const std::string tabsId = found.parent->id;
        const std::string nodeId = found.node->id;
        auto node = detach(next, found);
        if (!node) return false;
        clear_preview(next, *node);
        if (!split_pane(next, *window, tabsId, std::move(*node), direction, fraction)) return false;
        focus_node(next, *window, nodeId);
        return true;
    });
}

// Drop a tab on a side of a pane: the drag's split, which may name a pane the
// tab does not live in.
inline bool layout_split_beside(LayoutDocument& doc, std::string_view tabId,
                                std::string_view targetTabs, LayoutDirection direction,
                                double fraction = 0.5) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr) return false;
        LayoutWindow* window = found.window;
        LayoutNode* target = layout_find(window->root, targetTabs);
        if (target == nullptr || target->kind != LayoutNode::Kind::Tabs) return false;
        // A pane cannot be split by the only tab in it, and a group cannot be
        // dropped inside itself.
        if (target->id == found.parent->id && target->children.size() < 2) return false;
        if (layout_find(*found.node, targetTabs) != nullptr) return false;
        const std::string targetId = target->id;
        const std::string nodeId = found.node->id;
        auto node = detach(next, found);
        if (!node) return false;
        clear_preview(next, *node);
        normalize_document(next);
        window = next.window(window->id);
        if (window == nullptr || !split_pane(next, *window, targetId, std::move(*node), direction, fraction))
            return false;
        focus_node(next, *window, nodeId);
        return true;
    });
}

// --- Splitting a panel -----------------------------------------------------
//
// The reader's split, as opposed to the tree primitives above and below
// it. Splitting a panel never cuts the window: a panel standing in the
// window gets a Multiplex made around it, in its own tab's place, and a
// panel already in a Multiplex subdivides inside it. Window splits
// still exist -- restored and imported layouts carry them, and a
// Multiplex dragged beside a pane makes one -- but no split chord, menu
// row, header button, palette command, drop on a panel's side or
// open-in-split produces one any more.

namespace layout_detail {

// Put `fresh`, already detached or newly made, in the new half of the
// panel `targetId` names. The panel is a tab, so its Multiplex takes
// that tab's place in its strip and every sibling tab stays where it
// was; a cell subdivides as the strip it is, tabs and all; a Multiplex
// itself grows a half inside its own stage.
inline bool split_panel_with_node(LayoutDocument& doc, LayoutWindow& window,
                                  const std::string& targetId, LayoutNode fresh,
                                  LayoutDirection direction, double fraction) {
    LayoutNode* target = layout_find(window.root, targetId);
    if (target == nullptr || fresh.kind == LayoutNode::Kind::Group ||
        fresh.kind == LayoutNode::Kind::Unknown)
        return false;
    if (target->kind == LayoutNode::Kind::Group) {
        if (target->children.empty()) return false;
        LayoutNode old = std::move(target->children.front());
        target->children.front() = split_between(
            doc, std::move(old), layout_tabs(doc.mint("tabs"), {std::move(fresh)}),
            direction, fraction);
        return true;
    }
    if (target->kind != LayoutNode::Kind::Panel) return false;
    LayoutNode* parent = layout_parent_of(window.root, targetId);
    if (parent == nullptr || parent->kind != LayoutNode::Kind::Tabs) return false;
    if (!enclosing_group(window, targetId).empty())
        return split_pane(doc, window, parent->id, std::move(fresh), direction,
                          fraction);
    LayoutNode old = *target;
    LayoutNode group = layout_group(
        doc.mint("group"), "",
        split_between(doc, layout_tabs(doc.mint("tabs"), {std::move(old)}),
                      layout_tabs(doc.mint("tabs"), {std::move(fresh)}), direction,
                      fraction));
    return replace_node(window, targetId, std::move(group));
}

// The panel a split keeps beside its target: the one the strip is
// showing, or -- when the target is the one showing -- the one the
// reader came from, else its nearest neighbour. A Multiplex and an
// empty cell don't count, so a split never nests one Multiplex inside
// another just because one sat in the strip.
inline std::string split_companion(LayoutDocument& doc, LayoutNode& tabs,
                                   const std::string& targetId) {
    const auto usable = [&](const LayoutNode& node) {
        return node.id != targetId && node.kind == LayoutNode::Kind::Panel &&
               !is_empty_cell(node.item);
    };
    if (const LayoutNode* shown = layout_selected_child(tabs);
        shown != nullptr && usable(*shown))
        return shown->id;
    if (const auto previous = doc.previousSelection.find(tabs.id);
        previous != doc.previousSelection.end())
        for (const LayoutNode& child : tabs.children)
            if (child.id == previous->second && usable(child)) return child.id;
    std::size_t at = tabs.children.size();
    for (std::size_t i = 0; i < tabs.children.size(); ++i)
        if (tabs.children[i].id == targetId) at = i;
    for (std::size_t step = 1; step < tabs.children.size(); ++step) {
        if (at + step < tabs.children.size() && usable(tabs.children[at + step]))
            return tabs.children[at + step].id;
        if (step <= at && usable(tabs.children[at - step]))
            return tabs.children[at - step].id;
    }
    return {};
}

}  // namespace layout_detail

// Split one panel in half.
//
// A strip with another panel in it keeps the meaning Split always had --
// the target moves to the new half and the conversation beside it stays
// on screen -- with the pair wrapped in a Multiplex instead of the
// window cut around them. A lone panel splits too, which it never could
// before: the new half is an empty Multiplex cell. The new half takes
// the keyboard either way.
inline bool layout_split_panel(LayoutDocument& doc, std::string_view tabId,
                               LayoutDirection direction, double fraction = 0.5,
                               std::string* groupTab = nullptr) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr ||
            found.node->kind == LayoutNode::Kind::Unknown ||
            (found.node->kind == LayoutNode::Kind::Panel &&
             is_empty_cell(found.node->item)))
            return false;
        LayoutWindow* window = found.window;
        const std::string nodeId = found.node->id;
        if (found.node->kind == LayoutNode::Kind::Group) {
            LayoutNode fresh = empty_cell_panel(next);
            const std::string freshId = fresh.id;
            if (!split_panel_with_node(next, *window, nodeId, std::move(fresh),
                                       direction, fraction))
                return false;
            if (groupTab != nullptr) *groupTab = std::string(kGroupTabPrefix) + nodeId;
            focus_node(next, *window, freshId);
            return true;
        }
        if (!enclosing_group(*window, nodeId).empty()) {
            const std::string tabsId = found.parent->id;
            if (found.parent->children.size() >= 2) {
                auto node = detach(next, found);
                if (!node) return false;
                clear_preview(next, *node);
                if (!split_pane(next, *window, tabsId, std::move(*node), direction,
                                fraction))
                    return false;
                focus_node(next, *window, nodeId);
                return true;
            }
            LayoutNode fresh = empty_cell_panel(next);
            const std::string freshId = fresh.id;
            if (!split_panel_with_node(next, *window, nodeId, std::move(fresh),
                                       direction, fraction))
                return false;
            focus_node(next, *window, freshId);
            return true;
        }
        const std::string companion = split_companion(next, *found.parent, nodeId);
        if (companion.empty()) {
            LayoutNode fresh = empty_cell_panel(next);
            const std::string freshId = fresh.id;
            if (!split_panel_with_node(next, *window, nodeId, std::move(fresh),
                                       direction, fraction))
                return false;
            if (groupTab != nullptr)
                for (const LayoutNode* group :
                     layout_nodes_of(window->root, LayoutNode::Kind::Group))
                    if (layout_find(*group, freshId) != nullptr)
                        *groupTab = layout_tab_id(*group);
            focus_node(next, *window, freshId);
            return true;
        }
        auto node = detach(next, found);
        if (!node) return false;
        clear_preview(next, *node);
        if (!split_panel_with_node(next, *window, companion, std::move(*node),
                                   direction, fraction))
            return false;
        if (groupTab != nullptr)
            for (const LayoutNode* group :
                 layout_nodes_of(window->root, LayoutNode::Kind::Group))
                if (layout_find(*group, nodeId) != nullptr)
                    *groupTab = layout_tab_id(*group);
        focus_node(next, *window, nodeId);
        return true;
    });
}

// Split a panel with a tab that is already open: the drag onto a panel's
// side and Open in Split on a thread that has a tab. The incoming tab
// moves into the new half, and a Multiplex it left with one pane gives
// that pane's tab back.
inline bool layout_split_panel_with(LayoutDocument& doc, std::string_view tabId,
                                    std::string_view targetTab,
                                    LayoutDirection direction,
                                    double fraction = 0.5, bool keepFocus = false) {
    if (tabId == targetTab) return layout_split_panel(doc, tabId, direction, fraction);
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        const Found target = find_tab(next, targetTab);
        if (found.node == nullptr || found.parent == nullptr || target.node == nullptr ||
            target.parent == nullptr || found.window != target.window ||
            found.node->kind == LayoutNode::Kind::Group ||
            found.node->kind == LayoutNode::Kind::Unknown ||
            (found.node->kind == LayoutNode::Kind::Panel &&
             is_empty_cell(found.node->item)) ||
            layout_find(*found.node, target.node->id) != nullptr ||
            layout_find(*target.node, found.node->id) != nullptr)
            return false;
        LayoutWindow* window = found.window;
        const std::string windowId = window->id;
        const std::string nodeId = found.node->id;
        const std::string targetId = target.node->id;
        const std::string focused = window->info.focused;
        const std::string sourceGroup = enclosing_group(*window, nodeId);
        auto node = detach(next, found);
        if (!node) return false;
        clear_preview(next, *node);
        normalize_document(next);
        window = next.window(windowId);
        if (window == nullptr ||
            !split_panel_with_node(next, *window, targetId, std::move(*node), direction,
                                   fraction))
            return false;
        unwrap_group_if_single_pane(next, *window, sourceGroup);
        focus_node(next, *window,
                   keepFocus && layout_find(window->root, focused) != nullptr ? focused
                                                                               : nodeId);
        return true;
    });
}

// The same split named by the pane under the pointer rather than by the
// panel it shows, which is what a drop knows.
inline bool layout_split_pane_with(LayoutDocument& doc, std::string_view tabId,
                                   std::string_view targetTabs,
                                   LayoutDirection direction, double fraction = 0.5) {
    std::string target;
    for (LayoutWindow& window : doc.windows)
        if (LayoutNode* tabs = layout_find(window.root, targetTabs);
            tabs != nullptr && tabs->kind == LayoutNode::Kind::Tabs)
            if (const LayoutNode* shown = layout_selected_child(*tabs))
                target = layout_tab_id(*shown);
    if (target.empty()) return false;
    return layout_split_panel_with(doc, tabId, target, direction, fraction);
}

// The Multiplex a tab stands in, as a tab id, or the tab itself when it
// is one. Empty when the tab stands in the window itself.
[[nodiscard]] inline std::string layout_group_of(LayoutDocument& doc,
                                                 std::string_view tabId) {
    const layout_detail::Found found = layout_detail::find_tab(doc, tabId);
    if (found.node == nullptr) return {};
    if (found.node->kind == LayoutNode::Kind::Group)
        return layout_tab_id(*found.node);
    const std::string group =
        layout_detail::enclosing_group(*found.window, found.node->id);
    return group.empty() ? std::string()
                         : std::string(kGroupTabPrefix) + group;
}

// Open something that is not open yet in the new half of the panel the
// named pane shows. An empty pane simply takes it: there is no panel
// there to split.
inline bool layout_open_in_split(LayoutDocument& doc, const std::string& tabId,
                                 std::string_view targetTabs = {},
                                 LayoutDirection direction = LayoutDirection::Right,
                                 bool keepFocus = false) {
    if (tabId.empty()) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        if (layout_place_of(next, tabId).found) return false;
        LayoutWindow* window = next.live_window();
        if (window == nullptr) return false;
        LayoutNode* target = tabs_or_focused(*window, targetTabs);
        if (target == nullptr) return false;
        const std::string focused = window->info.focused;
        if (target->children.empty()) {
            next.items[tabId] = layout_item_for(tabId);
            LayoutNode panel = layout_panel(next.mint("panel"), tabId);
            const std::string nodeId = panel.id;
            insert_tab(next, *target, std::move(panel));
            focus_node(next, *window, nodeId);
            return true;
        }
        const LayoutNode* shown = layout_selected_child(*target);
        if (shown == nullptr) return false;
        const std::string targetId = shown->id;
        next.items[tabId] = layout_item_for(tabId);
        LayoutNode panel = layout_panel(next.mint("panel"), tabId);
        const std::string nodeId = panel.id;
        if (!split_panel_with_node(next, *window, targetId, std::move(panel), direction,
                                   0.5))
            return false;
        focus_node(next, *window, keepFocus && !focused.empty() ? focused : nodeId);
        return true;
    });
}

// Move a tab into a strip, at a place or at the strip's own idea of one. The
// drag's centre drop and its strip drop are this one operation with and
// without an index.
inline bool layout_move_to_tabs(LayoutDocument& doc, std::string_view tabId, std::string_view tabsId,
                                std::optional<std::size_t> index = std::nullopt, bool focus = true) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr) return false;
        if (layout_find(*found.node, tabsId) != nullptr) return false;  // into itself
        LayoutWindow* window = found.window;
        // The strip may be in another window: a cross-window drag is the same
        // operation, which is the point of keeping windows in the model.
        LayoutNode* target = nullptr;
        for (LayoutWindow& candidate : next.windows) {
            target = layout_find(candidate.root, tabsId);
            if (target != nullptr) {
                window = &candidate;
                break;
            }
        }
        if (target == nullptr || target->kind != LayoutNode::Kind::Tabs) return false;
        if (target->id == found.parent->id && !index) return false;
        const std::string nodeId = found.node->id;
        const std::string targetId = target->id;
        const std::string windowId = window->id;
        const std::string sourceWindow = found.window->id;
        const std::string sourceGroup = enclosing_group(*found.window, nodeId);
        auto node = detach(next, found);
        if (!node) return false;
        clear_preview(next, *node);
        normalize_document(next);
        window = next.window(windowId);
        target = window == nullptr ? nullptr : layout_find(window->root, targetId);
        if (target == nullptr) return false;
        insert_tab(next, *target, std::move(*node), index);
        // A chat dragged out of a Multiplex doesn't leave a mini
        // window wrapped around the one pane that stayed.
        if (LayoutWindow* source = next.window(sourceWindow))
            unwrap_group_if_single_pane(next, *source, sourceGroup);
        if (focus) focus_node(next, *window, nodeId);
        return true;
    });
}

// Reorder inside a strip. `to` is the place the tab ends up in, counted after
// it leaves, which is what a drag resolver produces.
inline bool layout_reorder(LayoutDocument& doc, std::string_view tabId, std::size_t to) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr) return false;
        LayoutNode* tabs = found.parent;
        const std::string selected = tabs->selected;
        auto node = detach(next, found);
        if (!node) return false;
        insert_tab(next, *tabs, std::move(*node), to);
        tabs->selected = selected;
        return true;
    });
}

// Move a pane one place along the reading order. The panes swap places rather
// than the tree being rebuilt around them, so a column inside a row keeps its
// shape and each position keeps its share.
inline bool layout_move_pane(LayoutDocument& doc, std::string_view tabsId, int delta) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_node(next, tabsId);
        if (found.node == nullptr || found.node->kind != LayoutNode::Kind::Tabs) return false;
        LayoutWindow* window = found.window;
        const auto leaves = layout_leaves(window->root);
        std::size_t at = leaves.size();
        for (std::size_t i = 0; i < leaves.size(); ++i)
            if (leaves[i]->id == tabsId) at = i;
        const long long to = static_cast<long long>(at) + delta;
        if (at >= leaves.size() || to < 0 || to >= static_cast<long long>(leaves.size()) || delta == 0)
            return false;
        LayoutNode* other = layout_find(window->root, leaves[static_cast<std::size_t>(to)]->id);
        if (other == nullptr) return false;
        std::swap(*found.node, *other);
        return true;
    });
}

// Every pane back into one strip, in reading order, showing what the reader
// was looking at.
inline bool layout_merge(LayoutDocument& doc, std::string_view windowId = {}) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        LayoutWindow* window = layout_detail::window_or_live(next, windowId);
        if (window == nullptr || layout_leaves(window->root).size() < 2) return false;
        const std::string focused = window->info.focused;
        std::vector<LayoutNode> children;
        std::string keepId;
        for (const LayoutNode* leaf : layout_leaves(window->root)) {
            if (keepId.empty()) keepId = leaf->id;
            for (const LayoutNode& child : leaf->children) children.push_back(child);
        }
        window->root = layout_tabs(keepId, std::move(children));
        // The focused node may be inside a group, so select what leads to it.
        const std::vector<std::string> path = layout_path(window->root, focused);
        if (path.size() > 1) window->root.selected = path[1];
        window->info.focused = focused;
        return true;
    });
}

// A divider drag: one divider moves, its two neighbours trade the difference,
// and nothing else in the split changes size.
inline bool layout_resize_split(LayoutDocument& doc, std::string_view splitId, std::size_t divider,
                                double firstFraction) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        const layout_detail::Found found = layout_detail::find_node(next, splitId);
        LayoutNode* split = found.node;
        if (split == nullptr || split->kind != LayoutNode::Kind::Split ||
            divider + 1 >= split->children.size())
            return false;
        const double pair = split->sizes[divider] + split->sizes[divider + 1];
        const double floor = std::min(next.settings.minFraction, pair / 2.0);
        split->sizes[divider] = std::clamp(firstFraction, floor, pair - floor);
        split->sizes[divider + 1] = pair - split->sizes[divider];
        return true;
    });
}

namespace layout_detail {

inline double adopt_shares(LayoutNode& node, const std::map<std::string, double>& leaves) {
    if (node.kind == LayoutNode::Kind::Tabs) {
        const auto it = leaves.find(node.id);
        return it == leaves.end() ? 0.0 : it->second;
    }
    if (node.kind != LayoutNode::Kind::Split) return 0.0;
    std::vector<double> sizes;
    double total = 0.0;
    for (LayoutNode& child : node.children) {
        const double share = adopt_shares(child, leaves);
        sizes.push_back(share);
        total += share;
    }
    if (total > 0.0) node.sizes = sizes;
    return total;
}

}  // namespace layout_detail

// Take the visible panes' shares back into the tree. A renderer that draws
// panes in a row drags dividers between panes, not between split children;
// this is how its numbers become fractions again without flattening anything.
inline bool layout_adopt_leaf_shares(LayoutDocument& doc, const std::vector<double>& shares,
                                     std::string_view windowId = {}) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        LayoutWindow* window = layout_detail::window_or_live(next, windowId);
        if (window == nullptr) return false;
        const auto leaves = layout_leaves(window->root);
        if (shares.size() != leaves.size() || leaves.size() < 2) return false;
        std::map<std::string, double> byId;
        for (std::size_t i = 0; i < leaves.size(); ++i) {
            if (!(shares[i] > 0.0) || !std::isfinite(shares[i])) return false;
            byId[leaves[i]->id] = shares[i];
        }
        layout_detail::adopt_shares(window->root, byId);
        return true;
    });
}

// --- Groups ---------------------------------------------------------------

// A tab becomes a Multiplex holding itself. A group inside a group is refused
// rather than drawn, which is the reference's rule for the menu item too.
inline bool layout_convert_to_group(LayoutDocument& doc, std::string_view tabId,
                                    const std::string& name = {}, std::string* groupTab = nullptr) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr ||
            found.node->kind == LayoutNode::Kind::Group)
            return false;
        for (const std::string& id : layout_path(found.window->root, found.node->id))
            if (const LayoutNode* node = layout_find(found.window->root, id);
                node != nullptr && node->kind == LayoutNode::Kind::Group)
                return false;
        LayoutNode* tabs = found.parent;
        const std::size_t at = found.index;
        auto node = detach(next, found);
        if (!node) return false;
        LayoutNode group = layout_group(next.mint("group"), name,
                                        layout_tabs(next.mint("tabs"), {std::move(*node)}));
        const std::string groupId = group.id;
        if (groupTab != nullptr) *groupTab = layout_tab_id(group);
        insert_tab(next, *tabs, std::move(group), at);
        focus_node(next, *found.window, groupId);
        return true;
    });
}

// A group becomes its chats again, in reading order, where the group
// sat in its strip. Alone in its pane it used to take the pane's place
// split and all, which meant undoing a split cut the window in two --
// the thing the split stopped doing. Empty cells don't come along:
// a hole in a grid isn't a tab somebody chose.
inline bool layout_ungroup(LayoutDocument& doc, std::string_view groupTab) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, groupTab);
        if (found.node == nullptr || found.parent == nullptr ||
            found.node->kind != LayoutNode::Kind::Group || found.node->children.empty())
            return false;
        LayoutWindow* window = found.window;
        const std::string tabsId = found.parent->id;
        const std::size_t at = found.index;
        const bool wasSelected = found.parent->selected == found.node->id;
        LayoutNode inside = std::move(found.node->children.front());
        std::vector<LayoutNode> chats;
        for (const LayoutNode* leaf : layout_leaves(inside))
            for (const LayoutNode& child : leaf->children)
                if (!(child.kind == LayoutNode::Kind::Panel && is_empty_cell(child.item)))
                    chats.push_back(child);
        auto gone = detach(next, found);
        if (!gone) return false;
        LayoutNode* tabs = layout_find(window->root, tabsId);
        if (tabs == nullptr) return false;
        std::size_t index = at;
        for (LayoutNode& child : chats) insert_tab(next, *tabs, std::move(child), index++);
        if (wasSelected && !chats.empty()) {
            // insert_tab moved them; the first one back is at `at`.
            if (at < tabs->children.size()) tabs->selected = tabs->children[at].id;
        }
        return true;
    });
}

// A panel tab's reader-chosen name. Empty clears it, which is how the menu's
// Reset Tab Name works; the prompt itself refuses an empty name, so clearing
// is always a named act rather than a slip in a field. Groups name themselves
// on their node and go through layout_rename_group below.
inline bool layout_rename_tab(LayoutDocument& doc, std::string_view tabId,
                              std::string name) {
    if (!can_rename_panel_tab(tabId) || is_group_tab(tabId)) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        const auto it = next.items.find(std::string(tabId));
        if (it == next.items.end() ||
            layout_detail::find_tab(next, tabId).node == nullptr)
            return false;
        if (name.empty()) it->second.extra.erase("tabName");
        else it->second.extra["tabName"] = std::move(name);
        return true;
    });
}

[[nodiscard]] inline std::string layout_tab_name(const LayoutDocument& doc,
                                                 std::string_view tabId) {
    const LayoutItem* item = doc.item(tabId);
    if (item == nullptr || !item->extra.is_object() ||
        !item->extra.contains("tabName") || !item->extra["tabName"].is_string())
        return {};
    const auto clean = clean_tab_name(item->extra["tabName"].get<std::string>());
    return clean.value_or(std::string());
}

// Another panel tab beside the one the reader pointed at, selected. The
// caller mints `freshId` because Search and a web page spell a copy
// differently; this operation owns the part both share. It refuses a kind a
// copy can't be independent for, an id the document already holds anywhere
// (a closed tab included), and a copy whose kind differs from its source.
// The copy starts unpinned and kept: keeping the original open wasn't a
// promise about this one, and a tab made on purpose is never a glance.
inline bool layout_duplicate_tab(LayoutDocument& doc, std::string_view tabId,
                                 const std::string& freshId,
                                 std::string copyName = {}) {
    if (!can_duplicate_panel_tab(tabId) || freshId.empty() ||
        surface_of(freshId) != surface_of(tabId))
        return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        if (next.items.count(freshId)) return false;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr ||
            found.parent->kind != LayoutNode::Kind::Tabs)
            return false;
        LayoutItem item = layout_item_for(freshId);
        if (!copyName.empty()) item.extra["tabName"] = std::move(copyName);
        next.items[freshId] = std::move(item);
        LayoutNode panel = layout_panel(next.mint("panel"), freshId);
        const std::string nodeId = panel.id;
        insert_tab(next, *found.parent, std::move(panel), found.index + 1);
        focus_node(next, *found.window, nodeId);
        return true;
    });
}

inline bool layout_rename_group(LayoutDocument& doc, std::string_view groupTab, std::string name) {
    if (name.empty()) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        const layout_detail::Found found = layout_detail::find_tab(next, groupTab);
        if (found.node == nullptr || found.node->kind != LayoutNode::Kind::Group) return false;
        found.node->name = std::move(name);
        return true;
    });
}

// The group's grid. Chats fill row by row, what will not fit becomes tabs in
// the last cell, and the cells with nothing in them say so rather than
// collapsing -- a grid the reader asked for keeps its shape.
inline bool layout_set_grid(LayoutDocument& doc, std::string_view groupTab, int columns, int rows) {
    if (columns < 1 || rows < 1 || columns > 4 || rows > 4) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, groupTab);
        if (found.node == nullptr || found.node->kind != LayoutNode::Kind::Group ||
            found.node->children.empty())
            return false;
        std::vector<LayoutNode> chats;
        for (const LayoutNode* leaf : layout_leaves(found.node->children.front()))
            for (const LayoutNode& child : leaf->children)
                if (!(child.kind == LayoutNode::Kind::Panel && is_empty_cell(child.item)))
                    chats.push_back(child);
        const std::size_t cells = static_cast<std::size_t>(columns * rows);
        std::vector<LayoutNode> strips;
        for (std::size_t cell = 0; cell < cells; ++cell) {
            std::vector<LayoutNode> here;
            if (cell < chats.size()) here.push_back(chats[cell]);
            if (cell + 1 == cells)
                for (std::size_t i = cells; i < chats.size(); ++i) here.push_back(chats[i]);
            if (here.empty()) {
                const std::string key = std::string(kEmptyCellPrefix) + next.mint("cell");
                next.items[key] = layout_item_for(key);
                here.push_back(layout_panel(next.mint("panel"), key));
            }
            strips.push_back(layout_tabs(next.mint("tabs"), std::move(here)));
        }
        LayoutNode inside;
        if (rows == 1) {
            inside = columns == 1 ? std::move(strips.front())
                                  : layout_split(next.mint("split"), LayoutAxis::Row, std::move(strips));
        } else if (columns == 1) {
            inside = layout_split(next.mint("split"), LayoutAxis::Column, std::move(strips));
        } else {
            std::vector<LayoutNode> lines;
            for (int row = 0; row < rows; ++row) {
                std::vector<LayoutNode> line;
                for (int column = 0; column < columns; ++column)
                    line.push_back(std::move(strips[static_cast<std::size_t>(row * columns + column)]));
                lines.push_back(layout_split(next.mint("split"), LayoutAxis::Row, std::move(line)));
            }
            inside = layout_split(next.mint("split"), LayoutAxis::Column, std::move(lines));
        }
        found.node->children.front() = std::move(inside);
        return true;
    });
}

// "Create new chat" in an empty cell turns the cell into that chat, in the
// place the cell already had.
inline bool layout_replace_tab(LayoutDocument& doc, std::string_view tabId, const std::string& fresh) {
    if (fresh.empty()) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        const layout_detail::Found found = layout_detail::find_tab(next, tabId);
        if (found.node == nullptr || found.node->kind != LayoutNode::Kind::Panel) return false;
        if (fresh != tabId && layout_place_of(next, fresh).found) return false;
        const bool pinned = next.items.count(std::string(tabId)) && next.items[std::string(tabId)].pinned;
        next.items.erase(std::string(tabId));
        next.items[fresh] = layout_item_for(fresh, pinned);
        found.node->item = fresh;
        layout_detail::focus_node(next, *found.window, found.node->id);
        return true;
    });
}

// --- Windows --------------------------------------------------------------
// This client draws one of these. The operations are here anyway, because a
// tear-off that has to be invented later is a tear-off that rewrites the
// model later, and because a document that arrives with three windows has to
// survive being edited by a build that shows one.

inline bool layout_add_window(LayoutDocument& doc, std::string* windowId = nullptr,
                              std::optional<LayoutFrame> frame = std::nullopt) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        LayoutWindow window;
        window.id = next.mint("window");
        window.root = layout_tabs(next.mint("tabs"));
        window.info.frame = frame;
        if (windowId != nullptr) *windowId = window.id;
        next.windows.push_back(std::move(window));
        return true;
    });
}

// A tab in a window of its own. Every conversation and every surface may go
// except one that already has a window.
inline bool layout_tear_off(LayoutDocument& doc, std::string_view tabId,
                            std::string* windowId = nullptr,
                            std::optional<LayoutFrame> frame = std::nullopt) {
    if (!can_tear_off(tabId)) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr) return false;
        if (found.window->root.kind == LayoutNode::Kind::Tabs &&
            found.window->root.children.size() == 1 && found.parent->id == found.window->root.id)
            return false;  // it is already a window of its own
        auto node = detach(next, found);
        if (!node) return false;
        const std::string nodeId = node->id;
        LayoutWindow window;
        window.id = next.mint("window");
        window.root = layout_tabs(next.mint("tabs"), {std::move(*node)});
        window.info.frame = frame;
        window.info.focused = nodeId;
        if (windowId != nullptr) *windowId = window.id;
        next.windows.push_back(std::move(window));
        return true;
    });
}

// Docking is an outer split at the size the panel remembers; popping out is
// an ordinary strip tab again. Both are document shapes, not window states.
inline bool layout_dock(LayoutDocument& doc, std::string_view tabId, LayoutDirection direction,
                        double fraction = 0.3, std::string_view windowId = {}) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        const Found found = find_tab(next, tabId);
        if (found.node == nullptr || found.parent == nullptr) return false;
        LayoutWindow* window = windowId.empty() ? found.window : next.window(windowId);
        if (window == nullptr) return false;
        const std::string target = window->id;
        const std::string nodeId = found.node->id;
        auto node = detach(next, found);
        if (!node) return false;
        normalize_document(next);
        window = next.window(target);
        if (window == nullptr) return false;
        LayoutNode pane = layout_tabs(next.mint("tabs"), {std::move(*node)});
        const double share = std::clamp(fraction, 0.05, 0.95);
        const bool after = layout_after(direction);
        LayoutNode root = std::move(window->root);
        if (root.kind == LayoutNode::Kind::Tabs && root.children.empty()) {
            window->root = std::move(pane);
            focus_node(next, *window, nodeId);
            return true;
        }
        window->root = layout_split(next.mint("split"), layout_axis_of(direction),
                                    after ? std::vector<LayoutNode>{std::move(root), std::move(pane)}
                                          : std::vector<LayoutNode>{std::move(pane), std::move(root)},
                                    after ? std::vector<double>{1.0 - share, share}
                                          : std::vector<double>{share, 1.0 - share});
        focus_node(next, *window, nodeId);
        return true;
    });
}

// Keep only the panels a predicate names, with the tree around them.
//
// A backend switch is the caller: conversations belong to the backend the
// reader left, and a configured page or Settings doesn't, so those tabs
// keep their splits, their Multiplex cells and their places in a strip
// rather than coming back as a flat row of tabs nobody arranged. The
// closed stack gets the same treatment, because it can name an old thread
// without a tab anywhere near it. Unknown nodes go, since a predicate over
// item ids can't say whose data one holds. An empty cell survives only as
// the shape of a group that still holds something real.
template <typename Keep>
bool layout_prune_panels(LayoutDocument& doc, Keep&& keep) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        const std::function<bool(const LayoutNode&)> holdsReal =
            [&](const LayoutNode& node) {
                if (node.kind == LayoutNode::Kind::Panel)
                    return !node.item.empty() && !is_empty_cell(node.item);
                return std::any_of(node.children.begin(), node.children.end(),
                                   holdsReal);
            };
        const std::function<std::optional<LayoutNode>(LayoutNode)> prune =
            [&](LayoutNode node) -> std::optional<LayoutNode> {
            if (node.kind == LayoutNode::Kind::Panel)
                return keep(std::string_view(node.item))
                           ? std::optional<LayoutNode>(std::move(node))
                           : std::nullopt;
            if (node.kind == LayoutNode::Kind::Unknown) return std::nullopt;
            std::vector<LayoutNode> children;
            std::vector<double> sizes;
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                if (auto child = prune(std::move(node.children[i]))) {
                    children.push_back(std::move(*child));
                    sizes.push_back(i < node.sizes.size() ? node.sizes[i] : 0.0);
                }
            }
            if (children.empty()) return std::nullopt;
            node.children = std::move(children);
            if (node.kind == LayoutNode::Kind::Split) node.sizes = std::move(sizes);
            if (node.kind == LayoutNode::Kind::Group && !holdsReal(node))
                return std::nullopt;
            return node;
        };
        for (LayoutWindow& window : next.windows) {
            auto root = prune(std::move(window.root));
            window.root = root && holdsReal(*root)
                              ? std::move(*root)
                              : layout_tabs(next.mint("tabs"));
        }
        std::vector<ClosedEntry> closed;
        for (ClosedEntry& entry : next.closed) {
            auto node = prune(std::move(entry.node));
            if (!node || !holdsReal(*node)) continue;
            entry.node = std::move(*node);
            closed.push_back(std::move(entry));
        }
        next.closed = std::move(closed);
        return true;
    });
}

// Closing a window keeps the rest, and the last window closing leaves an empty
// home rather than a document with nothing in it.
inline bool layout_close_window(LayoutDocument& doc, std::string_view windowId, bool bank = true) {
    return layout_apply(doc, [&](LayoutDocument& next) {
        const auto it = std::find_if(next.windows.begin(), next.windows.end(),
                                     [&](const LayoutWindow& w) { return w.id == windowId; });
        if (it == next.windows.end()) return false;
        if (bank && !layout_panes(*it).empty() && !layout_panes(*it).front().tabIds.empty()) {
            ClosedEntry entry;
            entry.id = next.mint("closed");
            entry.node = it->root;
            entry.origin.window = it->id;
            entry.origin.how = "window";
            next.closed.push_back(std::move(entry));
        }
        next.windows.erase(it);
        return true;
    });
}

// The chats a window is showing, one per pane: what a split-view link names,
// and what opening one has to put back side by side.
[[nodiscard]] inline std::vector<std::string> layout_split_sessions(const LayoutWindow& window) {
    std::vector<std::string> out;
    for (const LayoutPane& pane : layout_panes(window))
        if (!pane.selected.empty() && !is_reserved_tab(pane.selected)) out.push_back(pane.selected);
    return out;
}

// Open the named chats as panes beside each other. Chats already open move to
// their pane; everything else the window held stays in the first pane, because
// following a link should not close anybody's work.
inline bool layout_show_split_sessions(LayoutDocument& doc, const std::vector<std::string>& sessions) {
    std::vector<std::string> wanted;
    for (const std::string& id : sessions)
        if (!id.empty() && !is_reserved_tab(id) &&
            std::find(wanted.begin(), wanted.end(), id) == wanted.end())
            wanted.push_back(id);
    if (wanted.size() < 2) return false;
    return layout_apply(doc, [&](LayoutDocument& next) {
        using namespace layout_detail;
        LayoutWindow* window = next.live_window();
        if (window == nullptr) return false;
        std::vector<LayoutNode> rest;
        std::map<std::string, LayoutNode> named;
        for (const LayoutNode* leaf : layout_leaves(window->root))
            for (const LayoutNode& child : leaf->children) {
                const std::string id = layout_tab_id(child);
                if (std::find(wanted.begin(), wanted.end(), id) != wanted.end()) named[id] = child;
                else rest.push_back(child);
            }
        std::vector<LayoutNode> panes;
        for (const std::string& id : wanted) {
            std::vector<LayoutNode> children;
            if (panes.empty()) children = std::move(rest);
            const auto it = named.find(id);
            if (it != named.end()) children.push_back(it->second);
            else {
                next.items[id] = layout_item_for(id);
                children.push_back(layout_panel(next.mint("panel"), id));
            }
            LayoutNode tabs = layout_tabs(next.mint("tabs"), children);
            tabs.selected = tabs.children.back().id;
            panes.push_back(std::move(tabs));
        }
        window->root = layout_split(next.mint("split"), LayoutAxis::Row, std::move(panes));
        const Found first = find_tab(next, wanted.front());
        if (first.node != nullptr) focus_node(next, *window, first.node->id);
        return true;
    });
}

}  // namespace ecs::model
