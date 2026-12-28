#pragma once

// Where the tree's panes sit, and where a dragged tab would land.
//
// Both are pure, and both are here rather than in a renderer because the
// renderer that draws nested splits and the drag session that previews a drop
// have to agree to the point. The measurements are the reference's: an 8pt
// gutter between ordinary split halves with the backdrop showing through it,
// every child keeping the larger of a tenth and 140pt where that fits and
// sharing equally where it does not, and a drop resolver whose strip wins
// first, whose panel has a 64pt dead band at the top, and whose quarters
// split before its centre joins.
//
// shell_layout.h builds the drawn frame on these rules, adding the strips
// this file doesn't know about.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "layout_ops.h"

namespace ecs::model {

inline constexpr double kLayoutGutter = 8.0;
inline constexpr double kLayoutTileSeam = 8.0;
inline constexpr double kLayoutMinPane = 140.0;
inline constexpr double kLayoutDropDeadBand = 64.0;
inline constexpr double kLayoutCardInset = 8.0;
inline constexpr double kLayoutStageInset = 4.0;

struct LayoutRect {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    [[nodiscard]] bool contains(double px, double py) const {
        return px >= x && px < x + width && py >= y && py < y + height;
    }
    [[nodiscard]] double area() const { return width * height; }
    bool operator==(const LayoutRect&) const = default;
};

// One split's children along its axis. Floors first, then the fractions share
// what is left in proportion; where the floors will not fit at all, the
// children share equally and the window does not grow to make room.
[[nodiscard]] inline std::vector<double> layout_child_extents(const std::vector<double>& sizes,
                                                               double usable,
                                                               double minFraction = 0.1) {
    const std::size_t count = sizes.size();
    if (count == 0 || !(usable > 0.0)) return std::vector<double>(count, 0.0);
    const double floor = std::max(minFraction * usable, kLayoutMinPane);
    if (floor * static_cast<double>(count) > usable)
        return std::vector<double>(count, usable / static_cast<double>(count));
    std::vector<double> out(count, 0.0);
    std::vector<bool> floored(count, false);
    double left = usable;
    // Children under the floor take it and leave the pool; the rest split
    // what remains by their fractions, which can put another one under.
    for (;;) {
        double pool = 0.0;
        for (std::size_t i = 0; i < count; ++i)
            if (!floored[i]) pool += sizes[i];
        if (pool <= 0.0) break;
        bool moved = false;
        for (std::size_t i = 0; i < count; ++i) {
            if (floored[i]) continue;
            out[i] = left * sizes[i] / pool;
            if (out[i] < floor) {
                out[i] = floor;
                floored[i] = true;
                left -= floor;
                moved = true;
            }
        }
        if (!moved) break;
    }
    return out;
}

namespace layout_detail {

inline void rects_into(const LayoutNode& node, LayoutRect rect, double minFraction,
                       std::map<std::string, LayoutRect>& out) {
    out[node.id] = rect;
    if (node.kind == LayoutNode::Kind::Group) {
        if (!node.children.empty())
            rects_into(node.children.front(),
                       LayoutRect{rect.x + kLayoutStageInset, rect.y + kLayoutStageInset,
                                  std::max(0.0, rect.width - 2 * kLayoutStageInset),
                                  std::max(0.0, rect.height - 2 * kLayoutStageInset)},
                       minFraction, out);
        return;
    }
    if (node.kind == LayoutNode::Kind::Tabs) {
        // Only the shown tab has a body, and it has the pane's.
        if (const LayoutNode* shown = layout_selected_child(node))
            rects_into(*shown, rect, minFraction, out);
        return;
    }
    if (node.kind != LayoutNode::Kind::Split || node.children.empty()) return;
    const bool row = node.axis == LayoutAxis::Row;
    const double gap = kLayoutGutter;
    const double extent = row ? rect.width : rect.height;
    const double usable = std::max(0.0, extent - gap * static_cast<double>(node.children.size() - 1));
    // Normalised first: extents are indexed by child below, and a sizes
    // vector that disagrees with the children -- a hand-edited document,
    // a shape a newer build wrote -- must not be a read past the end.
    const std::vector<double> extents = layout_child_extents(
        layout_normalized_sizes(node.sizes, node.children.size(), 0.0), usable,
        minFraction);
    double at = row ? rect.x : rect.y;
    for (std::size_t i = 0; i < node.children.size(); ++i) {
        const LayoutRect child = row ? LayoutRect{at, rect.y, extents[i], rect.height}
                                     : LayoutRect{rect.x, at, rect.width, extents[i]};
        rects_into(node.children[i], child, minFraction, out);
        at += extents[i] + gap;
    }
}

}  // namespace layout_detail

// Every visible node's rect, by node id: splits, strips, the tab each strip
// shows, and inside a shown group, the mini window's own panes.
[[nodiscard]] inline std::map<std::string, LayoutRect> layout_rects(const LayoutDocument& doc,
                                                                      const LayoutWindow& window,
                                                                      LayoutRect rect) {
    std::map<std::string, LayoutRect> out;
    layout_detail::rects_into(window.root, rect, doc.settings.minFraction, out);
    return out;
}

// --- Drops ----------------------------------------------------------------

struct LayoutStripFrame {
    std::string window;
    std::string tabs;
    LayoutRect rect;
    // Each header in the strip, by node id, in strip order.
    std::vector<std::pair<std::string, LayoutRect>> headers;
};

struct LayoutPanelFrame {
    std::string window;
    std::string tabs;   // the strip whose body this is
    std::string node;   // the tab it is showing
    LayoutRect rect;
};

struct LayoutDrop {
    enum class Kind { None, Strip, Split, Join };
    Kind kind = Kind::None;
    std::string window;
    std::string tabs;
    std::size_t index = 0;  // Strip: where it lands, counted after it leaves
    LayoutDirection direction = LayoutDirection::Right;
    LayoutRect preview;
    [[nodiscard]] bool valid() const { return kind != Kind::None; }
};

// Where a dragged tab lands. `dragged` is its node id and `excluded` the nodes
// that cannot be targets -- its own pane and everything inside it, which the
// caller knows because it built the frames. Hidden cells simply have no frame.
//
// The strip wins first, because a strip sits inside its pane's rect and a
// reader aiming at a gap between headers is not asking for a split. Outside a
// strip the smallest panel under the pointer wins, which is what makes a mini
// window's cells reachable inside the pane that holds them.
[[nodiscard]] inline LayoutDrop layout_resolve_drop(double x, double y,
                                                    const std::vector<LayoutStripFrame>& strips,
                                                    const std::vector<LayoutPanelFrame>& panels,
                                                    const std::string& dragged,
                                                    const std::vector<std::string>& excluded = {}) {
    const auto isExcluded = [&](const std::string& id) {
        return std::find(excluded.begin(), excluded.end(), id) != excluded.end();
    };
    const LayoutStripFrame* strip = nullptr;
    for (const LayoutStripFrame& candidate : strips)
        if (candidate.rect.contains(x, y) &&
            (strip == nullptr || candidate.rect.area() < strip->rect.area()))
            strip = &candidate;
    if (strip != nullptr && !isExcluded(strip->tabs)) {
        LayoutDrop drop;
        drop.kind = LayoutDrop::Kind::Strip;
        drop.window = strip->window;
        drop.tabs = strip->tabs;
        double edge = strip->rect.x;
        for (const auto& [id, rect] : strip->headers) {
            if (id == dragged) continue;  // counted after it leaves
            if (x < rect.x + rect.width / 2.0) break;
            ++drop.index;
            edge = rect.x + rect.width;
        }
        drop.preview = LayoutRect{edge, strip->rect.y, 2.0, strip->rect.height};
        return drop;
    }
    const LayoutPanelFrame* panel = nullptr;
    for (const LayoutPanelFrame& candidate : panels)
        if (candidate.rect.contains(x, y) && !isExcluded(candidate.tabs) &&
            !isExcluded(candidate.node) &&
            (panel == nullptr || candidate.rect.area() < panel->rect.area()))
            panel = &candidate;
    if (panel == nullptr) return {};
    const LayoutRect& r = panel->rect;
    if (y < r.y + kLayoutDropDeadBand) return {};
    LayoutDrop drop;
    drop.window = panel->window;
    drop.tabs = panel->tabs;
    const double across = (x - r.x) / std::max(1.0, r.width);
    const double down = (y - r.y) / std::max(1.0, r.height);
    // Quarters, sides before top and bottom, and the preview is exactly the
    // half the new pane would take.
    if (across < 0.25 || across > 0.75) {
        drop.kind = LayoutDrop::Kind::Split;
        drop.direction = across < 0.25 ? LayoutDirection::Left : LayoutDirection::Right;
        drop.preview = LayoutRect{across < 0.25 ? r.x : r.x + r.width / 2.0, r.y, r.width / 2.0,
                                  r.height};
    } else if (down < 0.25 || down > 0.75) {
        drop.kind = LayoutDrop::Kind::Split;
        drop.direction = down < 0.25 ? LayoutDirection::Up : LayoutDirection::Down;
        drop.preview = LayoutRect{r.x, down < 0.25 ? r.y : r.y + r.height / 2.0, r.width,
                                  r.height / 2.0};
    } else {
        drop.kind = LayoutDrop::Kind::Join;
        drop.preview = r;
    }
    return drop;
}

// Land a resolved drop as one document operation, which is what a drag session
// does on release. A cancelled drag simply never calls this.
inline bool layout_apply_drop(LayoutDocument& doc, std::string_view tabId, const LayoutDrop& drop) {
    switch (drop.kind) {
        case LayoutDrop::Kind::None: return false;
        case LayoutDrop::Kind::Strip:
            // Its own strip at its own place is not a move.
            if (const LayoutPlace place = layout_place_of(doc, tabId);
                place.found && place.parent == drop.tabs)
                return layout_reorder(doc, tabId, drop.index);
            return layout_move_to_tabs(doc, tabId, drop.tabs, drop.index);
        case LayoutDrop::Kind::Join: return layout_move_to_tabs(doc, tabId, drop.tabs);
        case LayoutDrop::Kind::Split:
            // A panel dropped on a panel's side splits that panel, and
            // a Multiplex is made around the pair where there wasn't
            // one. A Multiplex itself can't go inside another, so
            // dragging one beside a pane still splits the tree it
            // lands in -- but only in the window, never in a cell.
            if (layout_split_pane_with(doc, tabId, drop.tabs, drop.direction))
                return true;
            if (!is_group_tab(tabId)) return false;
            for (LayoutWindow& window : doc.windows)
                if (layout_find(window.root, drop.tabs) != nullptr &&
                    !layout_detail::enclosing_group(window, drop.tabs).empty())
                    return false;
            return layout_split_beside(doc, tabId, drop.tabs, drop.direction);
    }
    return false;
}

}  // namespace ecs::model
