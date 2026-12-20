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
#include <string>
#include <vector>

#include "layout_geometry.h"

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

struct ShellFrame {
    std::vector<ShellLeaf> leaves;
    std::vector<ShellDivider> dividers;
    std::vector<ShellStage> stages;
    int top_count = 0;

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
    int top_next = 0;
    int cell_next = 0;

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
        leaf.pane = mini ? out.top_count + cell_next++ : top_next++;
        leaf.first_top = !mini && leaf.pane == 0;
        const LayoutNode* shown = layout_selected_child(n);
        if (shown != nullptr) {
            leaf.selected = layout_tab_id(*shown);
            leaf.group_selected = shown->kind == LayoutNode::Kind::Group;
        }
        out.leaves.push_back(leaf);
        if (shown != nullptr && shown->kind == LayoutNode::Kind::Group &&
            !shown->children.empty()) {
            const double strip = mini ? mini_strip : outer_strip;
            ShellStage stage;
            stage.group_tab = leaf.selected;
            stage.leaf = rect;
            stage.pane = leaf.pane;
            stage.stage = LayoutRect{rect.x, rect.y + strip, rect.width,
                                     std::max(0.0, rect.height - strip)};
            stage.mini = LayoutRect{
                stage.stage.x + kShellMiniInset,
                stage.stage.y + kShellMiniInset,
                std::max(0.0, stage.stage.width - 2 * kShellMiniInset),
                std::max(0.0, stage.stage.height - 2 * kShellMiniInset)};
            out.stages.push_back(stage);
            node(shown->children.front(), stage.mini, true, leaf.selected, true);
        }
    }
};

}  // namespace shell_detail

[[nodiscard]] inline ShellFrame shell_frame(const LayoutDocument& doc,
                                            const LayoutWindow& window,
                                            LayoutRect workspace,
                                            double outer_strip,
                                            double mini_strip = 36.0) {
    ShellFrame out;
    out.top_count = static_cast<int>(layout_leaves(window.root).size());
    shell_detail::Walk walk{out, doc.settings.minFraction, outer_strip, mini_strip};
    walk.node(window.root, workspace, false, "", false);
    return out;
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
