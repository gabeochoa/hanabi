#pragma once

// Pinch to zoom into panes, as a value.
//
// The reference's zoom stops are semantic, and that word is doing real work:
// a path names named Multiplex groups down from the window and may end in
// one leaf panel, while splits and strips are geometry and never a stop.
// A pinch over a cell of a Multiplex the reader hasn't entered yet takes
// the Multiplex, because that's the window they were pointing into; the
// next pinch takes the cell. A trailing panel still draws as its strip, so
// being fully zoomed looks like an ordinary tab and switching to a sibling
// doesn't fall out of the zoom.
//
// This file is the part that has to be right when nobody is looking. It
// knows no entities, no window and no trackpad: the path rules, the pinch
// detent and the portal rect are pure, and the unit test drives them with
// the same shapes the shell draws. The macOS monitor lives in
// pinch_bridge.mm, because the library's gesture is a bare drained delta
// with no anchor and no phase (afterhours_gaps.md #657).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../ui/design_tokens.h"
#include "../core/layout_geometry.h"

namespace ecs::model {

// A zoom path for one window. `window` keeps a path restored against a
// different layout from naming nodes in a window it never belonged to.
struct PaneZoomPath {
    std::string window;
    std::vector<std::string> nodes;  // semantic stops, outermost first

    [[nodiscard]] bool empty() const { return nodes.empty(); }
    bool operator==(const PaneZoomPath&) const = default;
};

[[nodiscard]] inline bool pane_zoom_is_multiplex(const LayoutNode& node) {
    // Every group in this document is a named Multiplex: windows are their
    // own record, and normalising names a group that arrived without one.
    return node.kind == LayoutNode::Kind::Group && !node.name.empty();
}

// The semantic path to a node, window excluded: every named Multiplex
// ancestor, the node itself when it's a Multiplex, and a trailing leaf
// only when the node is a panel. A split or a strip answers with its
// Multiplex ancestors, because neither is somewhere a reader can stand.
[[nodiscard]] inline std::vector<std::string> pane_zoom_semantic_path(
    const LayoutWindow& window, std::string_view nodeId) {
    const std::vector<std::string> path = layout_path(window.root, nodeId);
    std::vector<std::string> out;
    for (const std::string& id : path) {
        const LayoutNode* node = layout_find(window.root, id);
        if (node == nullptr) continue;
        if (pane_zoom_is_multiplex(*node) ||
            (id == nodeId && node->kind == LayoutNode::Kind::Panel))
            out.push_back(id);
    }
    return out;
}

// Drops levels whose node left the tree or stopped being the next semantic
// level below the entry above it. This is what makes closing the zoomed
// pane land on its parent instead of on nothing, and it's why the renderer
// can ask for a root every frame without checking first.
[[nodiscard]] inline PaneZoomPath pane_zoom_trim(const PaneZoomPath& path,
                                                 const LayoutDocument& doc) {
    const LayoutWindow* window = doc.window(path.window);
    if (window == nullptr) window = doc.live_window();
    if (window == nullptr) return {};
    PaneZoomPath out;
    out.window = window->id;
    for (const std::string& id : path.nodes) {
        const LayoutNode* node = layout_find(window->root, id);
        if (node == nullptr || (!pane_zoom_is_multiplex(*node) &&
                                node->kind != LayoutNode::Kind::Panel))
            break;
        std::vector<std::string> want = out.nodes;
        want.push_back(id);
        const std::vector<std::string> semantic =
            pane_zoom_semantic_path(*window, id);
        if (semantic.size() < want.size() ||
            !std::equal(want.begin(), want.end(), semantic.begin()))
            break;
        out.nodes.push_back(id);
        if (node->kind == LayoutNode::Kind::Panel) break;  // a panel ends it
    }
    return out;
}

[[nodiscard]] inline const LayoutNode* pane_zoom_tabs_parent(
    const LayoutWindow& window, std::string_view panel) {
    const LayoutNode* parent = layout_parent_of(window.root, panel);
    return parent != nullptr && parent->kind == LayoutNode::Kind::Tabs
               ? parent
               : nullptr;
}

// The node the window draws for a zoom path, or nullptr for the whole
// window. A trailing panel draws as its strip -- the reference's rule, and
// the reason the tab header, the siblings and the + are still there when
// the reader is all the way in.
[[nodiscard]] inline const LayoutNode* pane_zoom_root(
    const PaneZoomPath& path, const LayoutDocument& doc) {
    const PaneZoomPath trimmed = pane_zoom_trim(path, doc);
    const LayoutWindow* window = doc.window(trimmed.window);
    if (window == nullptr || trimmed.nodes.empty()) return nullptr;
    const std::string& last = trimmed.nodes.back();
    if (const LayoutNode* tabs = pane_zoom_tabs_parent(*window, last))
        return layout_find(window->root, last)->kind == LayoutNode::Kind::Panel
                   ? tabs
                   : layout_find(window->root, last);
    return layout_find(window->root, last);
}

// Whether a panel stands at the zoom root: the trailing panel, or a tab
// the reader switched to in its strip.
[[nodiscard]] inline bool pane_zoom_is_root_panel(const PaneZoomPath& path,
                                                  std::string_view panel,
                                                  const LayoutDocument& doc) {
    const PaneZoomPath trimmed = pane_zoom_trim(path, doc);
    const LayoutWindow* window = doc.window(trimmed.window);
    if (window == nullptr || trimmed.nodes.empty()) return false;
    if (panel == trimmed.nodes.back()) return true;
    const LayoutNode* tabs =
        pane_zoom_tabs_parent(*window, trimmed.nodes.back());
    if (tabs == nullptr) return false;
    const LayoutNode* own = pane_zoom_tabs_parent(*window, panel);
    return own != nullptr && own->id == tabs->id;
}

[[nodiscard]] inline std::string pane_zoom_next_down(
    const std::vector<std::string>& current, std::string_view hit,
    const LayoutWindow& window) {
    const std::vector<std::string> semantic =
        pane_zoom_semantic_path(window, hit);
    if (current.empty())
        return semantic.empty() ? std::string() : semantic.front();
    const auto at = std::find(semantic.begin(), semantic.end(), current.back());
    if (at == semantic.end() || at + 1 == semantic.end()) return {};
    return *(at + 1);
}

// The stop one pinch in would take. Ordinarily the next semantic level
// toward the hit; at a trailing panel whose strip also holds a Multiplex,
// the first Multiplex under that strip toward the hit. A plain leaf is the
// end, but a group tab selected or hovered in the same strip never is --
// the reader who switched tabs while zoomed is looking at a mini window,
// and a pinch on it has to go somewhere.
[[nodiscard]] inline std::string pane_zoom_next_stop(
    const std::vector<std::string>& current, std::string_view hit,
    const LayoutWindow& window) {
    if (const std::string next = pane_zoom_next_down(current, hit, window);
        !next.empty())
        return next;
    if (current.empty()) return {};
    const LayoutNode* tabs = pane_zoom_tabs_parent(window, current.back());
    if (tabs == nullptr || layout_find(*tabs, hit) == nullptr) return {};
    for (const std::string& id : pane_zoom_semantic_path(window, hit)) {
        const LayoutNode* node = layout_find(window.root, id);
        if (node != nullptr && pane_zoom_is_multiplex(*node) &&
            layout_find(*tabs, id) != nullptr)
            return id;
    }
    return {};
}

[[nodiscard]] inline PaneZoomPath pane_zoom_in(const PaneZoomPath& path,
                                               std::string_view hit,
                                               const LayoutDocument& doc) {
    PaneZoomPath trimmed = pane_zoom_trim(path, doc);
    const LayoutWindow* window = doc.window(trimmed.window);
    if (window == nullptr) return trimmed;
    const std::string next = pane_zoom_next_stop(trimmed.nodes, hit, *window);
    if (next.empty()) return trimmed;
    if (!pane_zoom_next_down(trimmed.nodes, hit, *window).empty()) {
        if (std::find(trimmed.nodes.begin(), trimmed.nodes.end(), next) ==
            trimmed.nodes.end())
            trimmed.nodes.push_back(next);
        return trimmed;
    }
    // Diving from a trailing panel into a group in its strip takes the
    // group's own path, so trim never sees a panel with levels under it
    // and stepping out answers the parent Multiplex.
    trimmed.nodes = pane_zoom_semantic_path(*window, next);
    return trimmed;
}

[[nodiscard]] inline PaneZoomPath pane_zoom_out(const PaneZoomPath& path,
                                                const LayoutDocument& doc) {
    PaneZoomPath trimmed = pane_zoom_trim(path, doc);
    if (!trimmed.nodes.empty()) trimmed.nodes.pop_back();
    return trimmed;
}

// Zoom straight to a node: a tab handle, a minimap tile, a breadcrumb
// ancestor. The window itself answers with the empty path.
[[nodiscard]] inline PaneZoomPath pane_zoom_to(std::string_view node,
                                               const LayoutWindow& window) {
    return PaneZoomPath{window.id, pane_zoom_semantic_path(window, node)};
}

// Multiplex levels in a window's deepest branch, for the minimap's L2/5.
[[nodiscard]] inline int pane_zoom_deepest(const LayoutNode& node) {
    int deepest = 0;
    for (const LayoutNode& child : node.children)
        deepest = std::max(deepest, pane_zoom_deepest(child));
    return (pane_zoom_is_multiplex(node) ? 1 : 0) + deepest;
}

// Who gets Escape. A composer holding words, an open find bar, a menu and a
// sheet all keep it; only an unclaimed press reaches zoom, and only while
// zoomed. Hanabi's ladder has more rungs than this (escape_system.h), so
// this names the rule the ladder's zoom rung reads rather than replacing it.
enum class PaneZoomEscape { Composer, Find, Menu, Sheet, Zoom, None };

[[nodiscard]] inline PaneZoomEscape pane_zoom_escape_owner(
    bool zoomed, bool composerWantsEscape, bool findOpen, bool menuOpen,
    bool sheetOpen) {
    if (composerWantsEscape) return PaneZoomEscape::Composer;
    if (findOpen) return PaneZoomEscape::Find;
    if (menuOpen) return PaneZoomEscape::Menu;
    if (sheetOpen) return PaneZoomEscape::Sheet;
    return zoomed ? PaneZoomEscape::Zoom : PaneZoomEscape::None;
}

// --- The gesture ----------------------------------------------------------
//
// One semantic level per pinch, latched. The reference learned this the
// hard way: a step re-roots the tree and removes the view under the cursor,
// so the rest of the finger movement can arrive as an ended/began pair, and
// a tracker that trusted phases re-armed itself on every step -- one pinch
// on hardware went all the way down. This detent outlives the re-root,
// segments gestures by an idle gap rather than by phases alone, latches
// for the rest of a continuous gesture whatever phases it carries, and
// holds a cooldown after a step. Time is injected, so the fence is tested
// as it runs.

enum class PinchPhase { Began, Changed, Ended, Cancelled, None };
enum class PinchStep { In, Out };

struct PinchTracker {
    double accumulated = 0.0;
    bool latched = false;
    std::optional<double> lastStepAt;
    std::optional<double> lastEventAt;

    // How far this gesture stands toward its step, for the highlight.
    [[nodiscard]] double progress() const {
        return std::min(std::abs(accumulated) / theme::motion::kPinchThreshold,
                        1.0);
    }

    // Whether a delta now could step. The highlight asks before it promises
    // a target the detent won't take.
    [[nodiscard]] bool armed(double time) const {
        if (lastStepAt &&
            time - *lastStepAt < theme::motion::kPinchCooldownSeconds)
            return false;
        if (latched && lastEventAt &&
            time - *lastEventAt <= theme::motion::kPinchIdleGapSeconds)
            return false;
        return true;
    }

    std::optional<PinchStep> feed(double delta, PinchPhase phase, double time) {
        if (lastEventAt &&
            time - *lastEventAt > theme::motion::kPinchIdleGapSeconds) {
            accumulated = 0.0;
            latched = false;
        }
        lastEventAt = time;
        if (phase == PinchPhase::Ended || phase == PinchPhase::Cancelled) {
            // A latched gesture stays latched through its end: the ended a
            // re-root provokes, and the began behind it, are the same fingers
            // until they actually stop for the idle gap.
            if (!latched) accumulated = 0.0;
            return std::nullopt;
        }
        if (latched) return std::nullopt;
        if (lastStepAt &&
            time - *lastStepAt < theme::motion::kPinchCooldownSeconds)
            return std::nullopt;
        accumulated += delta;
        if (accumulated >= theme::motion::kPinchThreshold)
            return step(PinchStep::In, time);
        if (accumulated <= -theme::motion::kPinchThreshold)
            return step(PinchStep::Out, time);
        return std::nullopt;
    }

    std::optional<PinchStep> step(PinchStep which, double time) {
        latched = true;
        lastStepAt = time;
        accumulated = 0.0;
        return which;
    }
};

// The portal rect at a progress: the exact tile at 0 and the exact workspace
// at 1, so neither endpoint can jump. Easing is the caller's -- the house
// curve applied to elapsed time, not baked in here, because a test that
// can't state a progress can't check an endpoint either.
[[nodiscard]] inline LayoutRect pane_zoom_portal_rect(LayoutRect tile,
                                                      LayoutRect workspace,
                                                      double progress) {
    const double t = std::clamp(progress, 0.0, 1.0);
    const auto mix = [t](double a, double b) { return a + (b - a) * t; };
    return LayoutRect{mix(tile.x, workspace.x), mix(tile.y, workspace.y),
                      mix(tile.width, workspace.width),
                      mix(tile.height, workspace.height)};
}

// The stored spelling: "window\x1fnode\x1fnode". Node ids are minted here
// or imported, and neither carries a unit separator, so this needs no
// escaping -- and a hand-edited value that names nothing trims to empty.
[[nodiscard]] inline std::string pane_zoom_encode(const PaneZoomPath& path) {
    if (path.nodes.empty()) return {};
    std::string out = path.window;
    for (const std::string& node : path.nodes) {
        out += '\x1f';
        out += node;
    }
    return out;
}

[[nodiscard]] inline PaneZoomPath pane_zoom_decode(std::string_view text) {
    PaneZoomPath out;
    while (!text.empty()) {
        const std::size_t at = text.find('\x1f');
        const std::string_view part = text.substr(0, at);
        if (out.window.empty() && out.nodes.empty())
            out.window = std::string(part);
        else if (!part.empty())
            out.nodes.push_back(std::string(part));
        if (at == std::string_view::npos) break;
        text.remove_prefix(at + 1);
    }
    if (out.nodes.empty()) return {};
    return out;
}

// The tile a pinch is about to dive into, named at the gesture's first
// movement and held: the highlight has to promise the tile the step will
// take, even when the hand drifts across a boundary before the threshold.
struct PinchPreview {
    std::string node;  // the stop, whose tile is highlighted
    std::string hit;   // the node under the fingers when the gesture began
    double progress = 0.0;
    bool zoomingIn = true;
};

// One transition, in the terms the painter needs. A snapshot of the workspace
// as it was, the tile the portal runs from or into, and when it started on
// the UI clock. Without pixels it's the crossfade.
struct PaneZoomTransition {
    bool live = false;
    bool deeper = true;
    double startedAt = 0.0;
    LayoutRect tile;
    LayoutRect workspace;
    std::vector<std::uint8_t> rgba;  // the whole window, top row first
    int pixelW = 0;
    int pixelH = 0;
    double pointW = 0.0;  // the window in points when the pixels were read
    double pointH = 0.0;
    std::uint64_t generation = 0;
    // The reader's panel duration as it stood when this zoom began, so a
    // change mid-flight doesn't stretch a portal already travelling.
    // Negative is a transition built without one -- tests, mostly -- and
    // those keep the tokens' own timings.
    double panelSeconds = -1.0;

    [[nodiscard]] bool has_snapshot() const {
        return !rgba.empty() && pixelW > 0;
    }
    [[nodiscard]] double seconds() const {
        if (panelSeconds >= 0.0) return panelSeconds;
        return has_snapshot() ? theme::motion::kPaneZoomPortalSeconds
                              : theme::motion::kPaneZoomCrossFadeSeconds;
    }
    [[nodiscard]] bool running(double now) const {
        return live && now - startedAt < seconds();
    }
    [[nodiscard]] double progress(double now) const {
        return seconds() <= 0.0
                   ? 1.0
                   : std::clamp((now - startedAt) / seconds(), 0.0, 1.0);
    }
};

// A zoom waiting for its snapshot. The drawable can't be read inside a frame
// -- Sokol's pass is open on the same queue -- so the step asks, the frame
// loop services the ask after it presents the old layout, and the next frame
// applies the path with that frame's pixels in hand. One frame, and the
// portal starts from what the reader was actually looking at.
struct PaneZoomPending {
    bool live = false;
    PaneZoomPath path;
    LayoutRect tile;
    bool deeper = true;
    std::string focusTabs;  // the strip to put the keyboard in, when known
};

struct PaneZoomState {
    PaneZoomPath path;
    PinchTracker tracker;
    std::optional<PinchPreview> preview;
    PaneZoomTransition transition;
    PaneZoomPending pending;
    std::uint64_t generation = 0;
    // When the path last moved, so the minimap can show itself for a moment
    // and then settle back to its plate.
    double changedAt = -100.0;
    bool minimapHover = false;
};

}  // namespace ecs::model
