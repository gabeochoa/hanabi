#pragma once

// The pinch, the Escape rung and the portal's snapshot, once a frame.
//
// pane_zoom.h decides what a path means and when a gesture steps; this file
// is where those decisions meet the app. It runs after the layout (so the
// workspace and the tiles are this frame's) and after Escape's ladder (so a
// press nothing else wanted can step out), and before focus routing and the
// UI systems, so the frame that applies a new root also puts the keyboard
// in a pane the reader can see.
//
// Zooming never edits the document. The one honest exception is the
// reference's: a trailing panel its strip isn't showing gets selected
// first, or the ordinary tab the reader zoomed to would draw somebody else.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../pinch_bridge.h"
#include "../resize_drive.h"
#include "../ui/viewport.h"
#include "../util/reading_prefs.h"
#include "tab_model.h"
#include "ui_clock.h"
#include "ui_imports.h"

namespace ecs {

inline bool pane_zoom_logging() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_PINCH_LOG");
        return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0;
    }();
    return on;
}

// Gestures a script stated at a point, in the bridge's own shape. The
// library's `pinch <delta>` command can't name a pane, which is half of
// #657; these arrive through the same drain a trackpad's events do.
inline std::vector<hanabi::pinch_bridge::Event>& pane_pinch_injected() {
    static std::vector<hanabi::pinch_bridge::Event> queue;
    return queue;
}

inline model::LayoutRect pane_zoom_workspace(const LayoutComponent& layout) {
    return model::LayoutRect{layout.workspace.x, layout.workspace.y,
                             layout.workspace.width, layout.workspace.height};
}

inline model::ShellFrame pane_zoom_frame(const AppComponent& app,
                                         const LayoutComponent& layout,
                                         const model::PaneZoomPath& path) {
    const auto* window = app.layoutDocument.live_window();
    if (window == nullptr) return {};
    return model::shell_frame(app.layoutDocument, *window,
                              pane_zoom_workspace(layout),
                              layout.tabStripHeight, 36.0, path);
}

// Put the keyboard somewhere the reader can see. The strip the gesture aimed
// at when it's drawn, otherwise the first drawn pane that isn't a stage --
// but only when the focused pane left the screen, because zooming out of a
// cell shouldn't take the keyboard away from the cell.
inline void pane_zoom_fix_focus(AppComponent& app,
                                const LayoutComponent& layout,
                                const std::string& focusTabs = "") {
    const model::ShellFrame frame =
        pane_zoom_frame(app, layout, model::effective_pane_zoom(app));
    const auto drawn = [&](int pane) {
        for (const model::ShellLeaf& leaf : frame.leaves)
            if (leaf.pane == pane && !leaf.group_selected) return true;
        return false;
    };
    int want = -1;
    for (const model::ShellLeaf& leaf : frame.leaves)
        if (!focusTabs.empty() && leaf.tabs == focusTabs &&
            !leaf.group_selected)
            want = leaf.pane;
    if (want < 0 && drawn(app.focusedPane)) return;
    if (want < 0)
        for (const model::ShellLeaf& leaf : frame.leaves)
            if (!leaf.group_selected) {
                want = leaf.pane;
                break;
            }
    if (want < 0 || want == app.focusedPane) return;
    app.focusedPane = want;
    app.paneFocusPending = want;
}

inline void pane_zoom_apply(AppComponent& app, const LayoutComponent& layout,
                            TabStripComponent* strip, model::PaneZoomPath path,
                            model::LayoutRect tile, bool deeper,
                            const std::string& focusTabs,
                            hanabi::resize_drive::DrawablePixels pixels = {}) {
    namespace M = model;
    app.paneZoom.path = M::pane_zoom_trim(path, app.layoutDocument);
    app.paneZoom.pending = {};
    Settings::get().set_pane_zoom_path(M::pane_zoom_encode(app.paneZoom.path));
    // A strip only the new root shows needs its pane before anything draws.
    if (strip != nullptr) M::repair_groups(*strip, app);
    pane_zoom_fix_focus(app, layout, focusTabs);
    M::PaneZoomTransition& t = app.paneZoom.transition;
    t = {};
    t.live = true;
    t.deeper = deeper;
    t.startedAt = hanabi::ui_clock::now_seconds();
    t.tile = tile;
    t.workspace = pane_zoom_workspace(layout);
    t.rgba = std::move(pixels.rgba);
    t.pixelW = pixels.w;
    t.pixelH = pixels.h;
    t.pointW = hanabi::viewport::width();
    t.pointH = hanabi::viewport::height();
    t.generation = ++app.paneZoom.generation;
    t.panelSeconds = hanabi::panel_animation::effective_seconds(
        Settings::get().get_panel_animation_ms(),
        hanabi::ui_clock::reduce_motion());
    // No duration, no transition. Reduce Motion used to leave the
    // crossfade standing in for travel; the reader said no motion, and a
    // veil fading over the new root is motion with better manners, not
    // an answer. The layout above is already final either way.
    if (t.panelSeconds <= 0.0) t.live = false;
    app.paneZoom.changedAt = t.startedAt;
    if (pane_zoom_logging())
        std::fprintf(stderr,
                     "[pinch] zoom deeper=%d nodes=%zu root=%s snapshot=%dx%d "
                     "tile=%.0f,%.0f %.0fx%.0f focus=%d\n",
                     (int) deeper, app.paneZoom.path.nodes.size(),
                     app.paneZoom.path.nodes.empty()
                         ? "-"
                         : app.paneZoom.path.nodes.back().c_str(),
                     t.pixelW, t.pixelH, tile.x, tile.y, tile.width,
                     tile.height, app.focusedPane);
}

// The one UI write, whoever asked: a pinch step, a tab handle, Escape, a
// minimap tile. It trims, selects a hidden trailing panel, prices the tile
// the portal needs from the frame that actually draws it, and either waits
// a frame for the workspace's pixels or applies at once.
inline void request_pane_zoom(AppComponent& app, const LayoutComponent& layout,
                              TabStripComponent* strip,
                              model::PaneZoomPath wanted,
                              const std::string& focusTabs = "") {
    namespace M = model;
    if (!Settings::get().pane_zoom_enabled()) return;
    const auto* window = app.layoutDocument.live_window();
    if (window == nullptr) return;
    const M::PaneZoomPath current =
        M::pane_zoom_trim(app.paneZoom.path, app.layoutDocument);
    M::PaneZoomPath next = M::pane_zoom_trim(wanted, app.layoutDocument);
    if (next == current) return;
    // A trailing panel its strip isn't showing is selected first.
    if (!next.nodes.empty()) {
        const M::LayoutNode* node =
            M::layout_find(window->root, next.nodes.back());
        const M::LayoutNode* tabs =
            M::pane_zoom_tabs_parent(*window, next.nodes.back());
        if (node != nullptr && node->kind == M::LayoutNode::Kind::Panel &&
            tabs != nullptr && tabs->selected != node->id) {
            M::layout_select(app.layoutDocument, M::layout_tab_id(*node));
            if (strip != nullptr) M::repair_groups(*strip, app);
            next = M::pane_zoom_trim(next, app.layoutDocument);
            window = app.layoutDocument.live_window();
        }
    }
    const bool deeper = next.nodes.size() > current.nodes.size();
    // The portal's tile, from a real frame either way: going in it's the
    // tile in the layout on screen, coming out it's where the node we left
    // stands in the parent, which this client can price before it draws it.
    M::LayoutRect tile = pane_zoom_workspace(layout);
    if (deeper && !next.nodes.empty()) {
        if (const auto rect =
                M::shell_tile_rect(pane_zoom_frame(app, layout, current),
                                   *window, next.nodes.back()))
            tile = *rect;
    } else if (!current.nodes.empty()) {
        if (const auto rect =
                M::shell_tile_rect(pane_zoom_frame(app, layout, next), *window,
                                   current.nodes.back()))
            tile = *rect;
    }
    if (hanabi::ui_clock::headless_run() ||
        hanabi::panel_animation::effective_ms(
            Settings::get().get_panel_animation_ms(),
            hanabi::ui_clock::reduce_motion()) <= 0) {
        pane_zoom_apply(app, layout, strip, next, tile, deeper, focusTabs);
        return;
    }
    hanabi::resize_drive::drawable_pixels_install();
    hanabi::resize_drive::request_drawable_pixels();
    app.paneZoom.pending.live = true;
    app.paneZoom.pending.path = next;
    app.paneZoom.pending.tile = tile;
    app.paneZoom.pending.deeper = deeper;
    app.paneZoom.pending.focusTabs = focusTabs;
}

// A tab handle, double-clicked: straight to that tab's own path -- the group
// for a Multiplex chip, the leaf otherwise -- and again on the zoomed node
// steps out one. Returns whether it was this switch's press to take.
inline bool pane_zoom_double_click(AppComponent& app,
                                   const LayoutComponent& layout,
                                   TabStripComponent* strip,
                                   const std::string& tabId) {
    namespace M = model;
    if (!Settings::get().get_double_click_tab_handle_zoom()) return false;
    const auto* window = app.layoutDocument.live_window();
    const M::LayoutPlace place = M::layout_place_of(app.layoutDocument, tabId);
    if (window == nullptr || !place.found) return false;
    const M::PaneZoomPath target = M::pane_zoom_to(place.node, *window);
    if (target.nodes.empty()) return false;
    const M::PaneZoomPath current =
        M::pane_zoom_trim(app.paneZoom.path, app.layoutDocument);
    // The strip holding the handle is where the keyboard belongs, unless
    // the zoom lands on a Multiplex, whose first cell takes it instead.
    if (current == target)
        request_pane_zoom(app, layout, strip,
                          M::pane_zoom_out(current, app.layoutDocument),
                          place.parent);
    else
        request_pane_zoom(app, layout, strip, target, place.parent);
    return true;
}

struct PaneZoomSystem : afterhours::System<AppComponent> {
    bool drawableProbe_ = false;
    void for_each_with(Entity&, AppComponent& app, float) override {
        namespace M = model;
        const auto* layout = find_singleton<LayoutComponent>();
        if (layout == nullptr) return;
        auto* strip = find_singleton<TabStripComponent>();
        const bool enabled = Settings::get().pane_zoom_enabled();
        app.paneZoomEnabled = enabled;
        const model::LayoutRect ws = pane_zoom_workspace(*layout);
        // The picture viewer keeps its pinch at every modifier, and a chat
        // is the only view with panes to zoom into.
        hanabi::pinch_bridge::configure(enabled && app.view == SmartView::Chat,
                                        !app.viewerImagePath.empty(), ws.x,
                                        ws.y, ws.width, ws.height);
        // The drawable probe has to be in before a zoom asks for pixels: it
        // learns the drawable at the start of a frame, and a pinch arrives
        // in the middle of one, so installing it on the step left the first
        // portal with nothing to reveal from. Measured in the windowed run.
        if (enabled && !drawableProbe_ && !hanabi::ui_clock::headless_run()) {
            drawableProbe_ = true;
            hanabi::resize_drive::drawable_pixels_install();
        }
        if (!enabled) {
            app.paneZoom.preview.reset();
            app.paneZoom.pending = {};
            (void) hanabi::pinch_bridge::take();
            pane_pinch_injected().clear();
            return;
        }

        // Trim first, every frame a zoom stands. Closing the zoomed pane,
        // deleting its Multiplex or importing another layout all land here,
        // and the reader ends up on the nearest level that still exists. An
        // unzoomed window isn't this system's to touch, though trimming an
        // empty path still names the live window in it: that bookkeeping
        // ran the focus repair below, which moved the keyboard off the
        // strip an imported layout had focused and into a Multiplex cell.
        // Nobody noticed while the pinch shipped off.
        if (const M::PaneZoomPath trimmed =
                M::pane_zoom_trim(app.paneZoom.path, app.layoutDocument);
            !app.paneZoom.path.nodes.empty() &&
            !(trimmed == app.paneZoom.path)) {
            app.paneZoom.path = trimmed;
            Settings::get().set_pane_zoom_path(M::pane_zoom_encode(trimmed));
            if (strip != nullptr) M::repair_groups(*strip, app);
            pane_zoom_fix_focus(app, *layout);
            app.paneZoom.changedAt = hanabi::ui_clock::now_seconds();
        }
        // A restored zoom arrives with the document's focus, which can name
        // a pane the zoom doesn't draw. The keyboard belongs on screen.
        if (!app.paneZoom.path.nodes.empty() && app.view == SmartView::Chat)
            pane_zoom_fix_focus(app, *layout);

        // A step that was waiting for the old layout's pixels.
        if (app.paneZoom.pending.live) {
            hanabi::resize_drive::DrawablePixels pixels;
            std::string why;
            const bool got =
                hanabi::resize_drive::take_drawable_pixels(pixels, why);
            if (got || !why.empty()) {
                if (!got && pane_zoom_logging())
                    std::fprintf(stderr, "[pinch] no snapshot: %s\n",
                                 why.c_str());
                const M::PaneZoomPending pending = app.paneZoom.pending;
                pane_zoom_apply(app, *layout, strip, pending.path, pending.tile,
                                pending.deeper, pending.focusTabs,
                                got ? std::move(pixels)
                                    : hanabi::resize_drive::DrawablePixels{});
            }
        }

        if (app.escape == EscapeIntent::ZoomOut) {
            app.escape = EscapeIntent::None;
            request_pane_zoom(
                app, *layout, strip,
                M::pane_zoom_out(app.paneZoom.path, app.layoutDocument));
        }

        std::vector<hanabi::pinch_bridge::Event> events =
            hanabi::pinch_bridge::take();
        for (auto& event : pane_pinch_injected()) events.push_back(event);
        pane_pinch_injected().clear();
        for (const auto& event : events) feed(app, *layout, strip, event);
    }

    // The node a pinch in would aim at: whatever's under the fingers while
    // it stands under the current root, else the focused pane, else the
    // first panel drawn. A pinch over a gutter shouldn't be a dead gesture.
    std::string target(AppComponent& app, const LayoutComponent& layout,
                       double x, double y, std::string* tabsOut = nullptr) {
        namespace M = model;
        const auto* window = app.layoutDocument.live_window();
        if (window == nullptr) return {};
        const M::PaneZoomPath path = M::effective_pane_zoom(app);
        const M::ShellFrame frame = pane_zoom_frame(app, layout, path);
        const auto usable = [&](const std::string& node) {
            return !node.empty() &&
                   !M::pane_zoom_next_stop(path.nodes, node, *window).empty();
        };
        if (const M::ShellLeaf* leaf = M::shell_leaf_at(frame, x, y)) {
            const std::string hit = M::shell_hit_node(frame, *window, x, y);
            if (usable(hit)) {
                if (tabsOut != nullptr) *tabsOut = leaf->tabs;
                return hit;
            }
        }
        const std::string& focused = app.pane().selectedId;
        if (const M::LayoutPlace place =
                M::layout_place_of(app.layoutDocument, focused);
            place.found && usable(place.node)) {
            if (tabsOut != nullptr) *tabsOut = app.pane().layoutTabs;
            return place.node;
        }
        for (const M::ShellLeaf& leaf : frame.leaves) {
            if (leaf.group_selected) continue;
            const M::LayoutNode* tabs = M::layout_find(window->root, leaf.tabs);
            const M::LayoutNode* shown =
                tabs != nullptr ? M::layout_selected_child(*tabs) : nullptr;
            if (shown != nullptr && usable(shown->id)) {
                if (tabsOut != nullptr) *tabsOut = leaf.tabs;
                return shown->id;
            }
        }
        return {};
    }

    void feed(AppComponent& app, const LayoutComponent& layout,
              TabStripComponent* strip,
              const hanabi::pinch_bridge::Event& event) {
        namespace M = model;
        if (app.view != SmartView::Chat || !app.viewerImagePath.empty()) return;
        const M::LayoutRect ws = pane_zoom_workspace(layout);
        if (!ws.contains(event.x, event.y)) return;
        const auto* window = app.layoutDocument.live_window();
        if (window == nullptr) return;
        M::PaneZoomState& zoom = app.paneZoom;
        if (zoom.tracker.lastEventAt && event.time - *zoom.tracker.lastEventAt >
                                            theme::motion::kPinchIdleGapSeconds)
            zoom.preview.reset();
        const M::PinchPhase phase =
            event.phase == hanabi::pinch_bridge::Phase::Began
                ? M::PinchPhase::Began
            : event.phase == hanabi::pinch_bridge::Phase::Ended
                ? M::PinchPhase::Ended
            : event.phase == hanabi::pinch_bridge::Phase::Cancelled
                ? M::PinchPhase::Cancelled
                : M::PinchPhase::Changed;
        // The target is named at the first movement and held.
        if (!zoom.preview && event.delta != 0.0 &&
            phase != M::PinchPhase::Ended &&
            phase != M::PinchPhase::Cancelled &&
            zoom.tracker.armed(event.time)) {
            const M::PaneZoomPath path = M::effective_pane_zoom(app);
            if (event.delta < 0.0) {
                if (!path.nodes.empty())
                    zoom.preview = M::PinchPreview{
                        path.nodes.back(), path.nodes.back(), 0.0, false};
            } else if (const std::string hit =
                           target(app, layout, event.x, event.y);
                       !hit.empty()) {
                if (const std::string next =
                        M::pane_zoom_next_stop(path.nodes, hit, *window);
                    !next.empty())
                    zoom.preview = M::PinchPreview{next, hit, 0.0, true};
            }
        }
        const auto step = zoom.tracker.feed(event.delta, phase, event.time);
        if (!step) {
            if (phase == M::PinchPhase::Ended ||
                phase == M::PinchPhase::Cancelled)
                zoom.preview.reset();
            else if (zoom.preview)
                zoom.preview->progress = zoom.tracker.progress();
            return;
        }
        const std::string hit =
            zoom.preview ? zoom.preview->hit : std::string();
        zoom.preview.reset();
        if (pane_zoom_logging())
            std::fprintf(stderr, "[pinch] step %s hit=%s at=%.1f,%.1f\n",
                         *step == M::PinchStep::In ? "in" : "out",
                         hit.empty() ? "-" : hit.c_str(), event.x, event.y);
        if (*step == M::PinchStep::Out) {
            request_pane_zoom(
                app, layout, strip,
                M::pane_zoom_out(app.paneZoom.path, app.layoutDocument));
            return;
        }
        std::string tabs;
        const std::string aim =
            hit.empty() ? target(app, layout, event.x, event.y, &tabs) : hit;
        if (aim.empty()) return;
        if (tabs.empty()) {
            if (const M::LayoutNode* parent =
                    M::layout_parent_of(window->root, aim);
                parent != nullptr && parent->kind == M::LayoutNode::Kind::Tabs)
                tabs = parent->id;
        }
        request_pane_zoom(
            app, layout, strip,
            M::pane_zoom_in(app.paneZoom.path, aim, app.layoutDocument), tabs);
    }
};

}  // namespace ecs
