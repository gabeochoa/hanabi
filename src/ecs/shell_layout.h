#pragma once

// The tree, as rectangles a renderer can draw.
//
// layout_geometry.h already walks the document, but it gives a group the
// whole pane its tab sits in, because nothing drew the strip above it yet.
// This walk knows about strips: a leaf is a card with its strip at the top,
// a selected Multiplex turns the card below that strip into a stage, and
// the mini window stands 4pt in from the stage with splits and strips of
// its own. One gutter at every depth -- 8pt, the window inset itself --
// and every split carries its dividers, so the tab bar, the pane renderer
// and the drag preview all read the same frame table instead of three
// copies of the arithmetic.
//
// Pane indices are assigned here too, and they're the contract with
// AppComponent::panes: the top-level leaves first, in reading order, then
// the cells of every selected Multiplex. Materialising the document
// (tab_model.h) fills the panes in exactly this order.

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "../util/small_vector.h"
#include "../core/layout_geometry.h"
#include "pane_zoom.h"

namespace ecs::model {

struct ShellLeaf {
    std::string tabs;
    LayoutRect rect;
    bool mini = false;
    bool first_top = false;
    bool first_in_group = false;
    int pane = 0;
    std::string group_tab;  // mini leaves: the Multiplex holding them
    std::string selected;   // the tab this strip shows
    bool group_selected = false;
};

struct ShellDivider {
    std::string split;
    std::size_t index = 0;
    LayoutRect gutter;
    LayoutRect split_rect;
    bool row = true;
    bool mini = false;
    double first_extent = 0.0;  // the neighbour before the gutter, in points
    double pair_extent = 0.0;   // both neighbours together
    double pair_fraction = 0.0;
};

struct ShellStage {
    std::string group_tab;
    LayoutRect leaf;
    LayoutRect stage;
    LayoutRect mini;
    int pane = 0;
};

// A frame table is rebuilt by the tab bar and the pane renderer every
// frame, and an ordinary window holds one leaf and nothing else. Inline
// room keeps that case off the heap; a wall of panes spills.
struct ShellFrame {
    hanabi::SmallVector<ShellLeaf, 4> leaves;
    hanabi::SmallVector<ShellDivider, 4> dividers;
    hanabi::SmallVector<ShellStage, 2> stages;
    int top_count = 0;
    // The semantic node this frame roots at, empty for the whole window.
    // A trailing panel roots at its strip, so this names the strip there.
    std::string zoom_root;

    [[nodiscard]] const ShellLeaf* leaf_for_pane(int pane) const {
        for (const ShellLeaf& leaf : leaves)
            if (leaf.pane == pane) return &leaf;
        return nullptr;
    }
};

inline constexpr double kShellMiniInset = 4.0;

namespace shell_detail {

struct Walk {
    ShellFrame& out;
    double min_fraction;
    double outer_strip;
    double mini_strip;
    // Pane indices come from the whole window's order, never from where
    // this walk started. Zooming is a render root, not a second layout:
    // the document, the tab entities and every pane's transcript stay
    // exactly where they were, and a zoomed cell is still the pane that
    // was already loading it.
    std::span<const std::string> pane_order;
    bool drew_outer = false;

    int pane_for(const std::string& tabs) const {
        for (std::size_t i = 0; i < pane_order.size(); ++i)
            if (pane_order[i] == tabs) return static_cast<int>(i);
        return 0;
    }

    void stage_for(const LayoutNode& group, LayoutRect leaf_rect,
                   LayoutRect stage_rect, int pane) {
        ShellStage stage;
        stage.group_tab = layout_tab_id(group);
        stage.leaf = leaf_rect;
        stage.pane = pane;
        stage.stage = stage_rect;
        stage.mini = LayoutRect{
            stage_rect.x + kShellMiniInset, stage_rect.y + kShellMiniInset,
            std::max(0.0, stage_rect.width - 2 * kShellMiniInset),
            std::max(0.0, stage_rect.height - 2 * kShellMiniInset)};
        out.stages.push_back(stage);
        if (!group.children.empty())
            node(group.children.front(), stage.mini, true, stage.group_tab, true);
    }

    void node(const LayoutNode& n, LayoutRect rect, bool mini,
              const std::string& group_tab, bool first_in_group) {
        if (n.kind == LayoutNode::Kind::Split && !n.children.empty()) {
            const bool row = n.axis == LayoutAxis::Row;
            const double extent = row ? rect.width : rect.height;
            const double usable = std::max(
                0.0, extent - kLayoutGutter *
                                  static_cast<double>(n.children.size() - 1));
            const std::vector<double> extents = layout_child_extents(
                layout_normalized_sizes(n.sizes, n.children.size(), 0.0), usable,
                min_fraction);
            double at = row ? rect.x : rect.y;
            for (std::size_t i = 0; i < n.children.size(); ++i) {
                const LayoutRect child =
                    row ? LayoutRect{at, rect.y, extents[i], rect.height}
                        : LayoutRect{rect.x, at, rect.width, extents[i]};
                node(n.children[i], child, mini, group_tab,
                     first_in_group && i == 0);
                at += extents[i];
                if (i + 1 < n.children.size()) {
                    ShellDivider d;
                    d.split = n.id;
                    d.index = i;
                    d.row = row;
                    d.mini = mini;
                    d.split_rect = rect;
                    d.gutter = row ? LayoutRect{at, rect.y, kLayoutGutter, rect.height}
                                   : LayoutRect{rect.x, at, rect.width, kLayoutGutter};
                    d.first_extent = extents[i];
                    d.pair_extent = extents[i] + extents[i + 1];
                    const double a = i < n.sizes.size() ? n.sizes[i] : 0.0;
                    const double b = i + 1 < n.sizes.size() ? n.sizes[i + 1] : 0.0;
                    d.pair_fraction = a + b;
                    out.dividers.push_back(std::move(d));
                    at += kLayoutGutter;
                }
            }
            return;
        }
        if (n.kind != LayoutNode::Kind::Tabs) {
            // A bare panel or group where a strip belongs: normalising
            // usually prevents it, and drawing nothing would lose a pane.
            if (!n.children.empty())
                node(n.children.front(), rect, mini, group_tab, first_in_group);
            return;
        }
        ShellLeaf leaf;
        leaf.tabs = n.id;
        leaf.rect = rect;
        leaf.mini = mini;
        leaf.first_in_group = first_in_group;
        leaf.group_tab = group_tab;
        leaf.pane = pane_for(n.id);
        leaf.first_top = !mini && !drew_outer;
        if (!mini) drew_outer = true;
        const LayoutNode* shown = layout_selected_child(n);
        if (shown != nullptr) {
            leaf.selected = layout_tab_id(*shown);
            leaf.group_selected = shown->kind == LayoutNode::Kind::Group;
        }
        out.leaves.push_back(leaf);
        if (shown != nullptr && shown->kind == LayoutNode::Kind::Group &&
            !shown->children.empty()) {
            const double strip = mini ? mini_strip : outer_strip;
            stage_for(*shown, rect,
                      LayoutRect{rect.x, rect.y + strip, rect.width,
                                 std::max(0.0, rect.height - strip)},
                      leaf.pane);
        }
    }
};

}  // namespace shell_detail

// Every strip a node shows: its own leaves, then the cells of whichever
// Multiplex each one has selected, all the way down.
using ShellPaneOrder = hanabi::SmallVector<std::string, 8>;

inline void shell_visible_tabs_into(const LayoutNode& node,
                                    ShellPaneOrder& out) {
    if (node.kind == LayoutNode::Kind::Split) {
        for (const LayoutNode& child : node.children)
            shell_visible_tabs_into(child, out);
        return;
    }
    if (node.kind == LayoutNode::Kind::Group) {
        if (!node.children.empty()) shell_visible_tabs_into(node.children.front(), out);
        return;
    }
    if (node.kind != LayoutNode::Kind::Tabs) return;
    if (std::find(out.begin(), out.end(), node.id) == out.end()) out.push_back(node.id);
    if (const LayoutNode* shown = layout_selected_child(node);
        shown != nullptr && shown->kind == LayoutNode::Kind::Group)
        shell_visible_tabs_into(*shown, out);
}

// The contract with AppComponent::panes, stated once. The top-level leaves
// first and the selected cells after them, exactly as before, then any
// strip only the zoom root shows. That last part matters when something
// outside the zoom -- a sidebar open, a chord -- moves an ancestor's
// selection: the zoomed mini window is still on screen, so its cells still
// need panes even though the whole window no longer selects them.
[[nodiscard]] inline ShellPaneOrder shell_pane_order(
    const LayoutDocument& doc, const LayoutWindow& window,
    const PaneZoomPath& zoom = {}) {
    ShellPaneOrder out;
    for (const LayoutNode* leaf : layout_leaves(window.root)) out.push_back(leaf->id);
    ShellPaneOrder visible;
    shell_visible_tabs_into(window.root, visible);
    for (const std::string& tabs : visible)
        if (std::find(out.begin(), out.end(), tabs) == out.end()) out.push_back(tabs);
    if (const LayoutNode* root = pane_zoom_root(zoom, doc)) {
        // A zoomed Multiplex's stage belongs to the strip holding it.
        if (const LayoutNode* parent = layout_parent_of(window.root, root->id);
            parent != nullptr && parent->kind == LayoutNode::Kind::Tabs &&
            std::find(out.begin(), out.end(), parent->id) == out.end())
            out.push_back(parent->id);
        ShellPaneOrder zoomed;
        shell_visible_tabs_into(*root, zoomed);
        for (const std::string& tabs : zoomed)
            if (std::find(out.begin(), out.end(), tabs) == out.end()) out.push_back(tabs);
    }
    return out;
}

[[nodiscard]] inline ShellFrame shell_frame(const LayoutDocument& doc,
                                            const LayoutWindow& window,
                                            LayoutRect workspace,
                                            double outer_strip,
                                            double mini_strip = 36.0,
                                            const PaneZoomPath& zoom = {}) {
    ShellFrame out;
    out.top_count = static_cast<int>(layout_leaves(window.root).size());
    const ShellPaneOrder order = shell_pane_order(doc, window, zoom);
    shell_detail::Walk walk{out, doc.settings.minFraction, outer_strip, mini_strip,
                            order};
    const LayoutNode* root = pane_zoom_root(zoom, doc);
    if (root == nullptr) {
        walk.node(window.root, workspace, false, "", false);
        return out;
    }
    out.zoom_root = root->id;
    if (root->kind == LayoutNode::Kind::Group) {
        // The mini window fills the workspace on its stage. There's no
        // outer strip above it any more -- the reader is inside it -- so
        // the stage takes the whole rect and the mini stands 4 in.
        const LayoutNode* parent = layout_parent_of(window.root, root->id);
        const int pane = parent != nullptr ? walk.pane_for(parent->id) : 0;
        walk.stage_for(*root, workspace, workspace, pane);
        return out;
    }
    // A strip inside a Multiplex keeps its mini chrome when it's the root:
    // the reference hands the zoomed root its real ancestor chain, so the
    // strip doesn't grow into an outer one just because nothing surrounds it.
    bool mini = false;
    std::string group_tab;
    for (const std::string& id : layout_path(window.root, root->id)) {
        const LayoutNode* at = layout_find(window.root, id);
        if (at != nullptr && at->kind == LayoutNode::Kind::Group) {
            mini = true;
            group_tab = layout_tab_id(*at);
        }
    }
    walk.node(*root, workspace, mini, group_tab, mini);
    return out;
}

// The tile a semantic node occupies in a frame, for the portal and the
// pinch highlight. A Multiplex is its stage, a panel is the whole card its
// strip draws -- the thing the reader pointed at, not just its body.
[[nodiscard]] inline std::optional<LayoutRect> shell_tile_rect(
    const ShellFrame& frame, const LayoutWindow& window, std::string_view nodeId) {
    const LayoutNode* node = layout_find(window.root, nodeId);
    if (node == nullptr) return std::nullopt;
    if (node->kind == LayoutNode::Kind::Group) {
        const std::string tab = layout_tab_id(*node);
        for (const ShellStage& stage : frame.stages)
            if (stage.group_tab == tab) return stage.stage;
        return std::nullopt;
    }
    const LayoutNode* tabs = node->kind == LayoutNode::Kind::Tabs
                                 ? node
                                 : layout_parent_of(window.root, nodeId);
    if (tabs == nullptr) return std::nullopt;
    for (const ShellLeaf& leaf : frame.leaves)
        if (leaf.tabs == tabs->id) return leaf.rect;
    return std::nullopt;
}

// The deepest drawn leaf under a point, and the semantic node it shows.
// Mini cells sit inside their outer leaf, so the smallest containing card
// is the one under the fingers.
[[nodiscard]] inline const ShellLeaf* shell_leaf_at(const ShellFrame& frame,
                                                    double x, double y) {
    const ShellLeaf* best = nullptr;
    for (const ShellLeaf& leaf : frame.leaves) {
        if (!leaf.rect.contains(x, y)) continue;
        if (best == nullptr || leaf.rect.area() <= best->rect.area()) best = &leaf;
    }
    return best;
}

[[nodiscard]] inline std::string shell_hit_node(const ShellFrame& frame,
                                                const LayoutWindow& window,
                                                double x, double y) {
    const ShellLeaf* leaf = shell_leaf_at(frame, x, y);
    if (leaf == nullptr) return {};
    const LayoutNode* tabs = layout_find(window.root, leaf->tabs);
    const LayoutNode* shown = tabs != nullptr ? layout_selected_child(*tabs) : nullptr;
    return shown != nullptr ? shown->id : std::string();
}

// The cells a selected Multiplex shows, in pane order. Materialising uses
// this rather than a full frame, because it doesn't know the window size
// and doesn't need to: only the order matters.
[[nodiscard]] inline std::vector<const LayoutNode*> shell_cell_leaves(
    const LayoutNode& root) {
    std::vector<const LayoutNode*> out;
    const std::function<void(const LayoutNode&, bool)> walk =
        [&](const LayoutNode& n, bool mini) {
            if (n.kind == LayoutNode::Kind::Split) {
                for (const LayoutNode& c : n.children) walk(c, mini);
                return;
            }
            if (n.kind != LayoutNode::Kind::Tabs) return;
            if (mini) out.push_back(&n);
            if (const LayoutNode* shown = layout_selected_child(n);
                shown != nullptr && shown->kind == LayoutNode::Kind::Group &&
                !shown->children.empty())
                walk(shown->children.front(), true);
        };
    walk(root, false);
    return out;
}

}  // namespace ecs::model
