#pragma once

// What pane zoom draws: the portal, the pinch highlight, and the minimap.
//
// The portal is the reference's transition taken literally. Going in, the
// old workspace stays on screen as one bitmap and the new root is revealed
// inside a rounded rect that runs from the real tile to the workspace;
// coming out, the parent commits underneath and the bitmap shrinks into the
// tile it came from. A transcript is never animated per frame either way.
//
// Afterhours clips rectangles, not corners (#630), so the rounded portal
// here is drawn the way shell_chrome.h cuts a card's corners: the straight
// runs are texture rects, and the two radius bands go a row at a time with
// the curve's own inset. That's about thirty blits a frame for 240ms, which
// is cheaper than the transcript relayout a geometry animation would cost.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "../ui/accessibility.h"
#include "../util/autorelease.h"
#include "../ui/viewport.h"
#include "pane_zoom_system.h"
#include "shell_chrome.h"
#include "ui_imports.h"

namespace ecs::pane_zoom_views {

inline RectangleType rect_of(model::LayoutRect r) {
    return RectangleType{static_cast<float>(r.x), static_cast<float>(r.y),
                         static_cast<float>(r.width),
                         static_cast<float>(r.height)};
}

struct SnapshotTexture {
    TextureType tex{};
    std::uint64_t generation = 0;
};

inline SnapshotTexture& snapshot_texture() {
    static SnapshotTexture value;
    return value;
}

// The transition's pixels as a texture, uploaded once per zoom and
// released when the transition ends. It used to stand until the next
// zoom, which held a whole Retina window -- and, uploaded dynamic, two
// slots of it plus a mip chain, about 78 MB at 3420x2148 -- for the
// rest of the process after a single pinch. Immutable now, because a
// snapshot never changes; the mips stay, since the portal shrinks it.
inline TextureType* texture_for(const model::PaneZoomTransition& t) {
    if (!t.has_snapshot()) return nullptr;
    SnapshotTexture& cache = snapshot_texture();
    if (cache.generation != t.generation) {
        const hanabi::AutoreleaseFrame framePool;
        if (cache.tex.img_id != 0) afterhours::unload_texture(cache.tex);
#if defined(AFTER_HOURS_USE_METAL)
        cache.tex = afterhours::metal_texture_detail::load_texture_from_pixels(
            t.rgba.data(), t.pixelW, t.pixelH);
#else
        cache.tex = afterhours::load_texture_from_rgba(
            const_cast<std::uint8_t*>(t.rgba.data()), t.pixelW, t.pixelH);
#endif
        cache.generation = t.generation;
    }
    return cache.tex.img_id != 0 ? &cache.tex : nullptr;
}

// One piece of the snapshot, named in the points it was captured at.
inline void draw_snapshot_piece(TextureType& tex,
                                const model::PaneZoomTransition& t,
                                RectangleType dest) {
    if (dest.width <= 0.0f || dest.height <= 0.0f || t.pointW <= 0.0 ||
        t.pointH <= 0.0)
        return;
    const float sx = static_cast<float>(t.pixelW / t.pointW);
    const float sy = static_cast<float>(t.pixelH / t.pointH);
    afterhours::draw_texture_pro(
        tex,
        RectangleType{dest.x * sx, dest.y * sy, dest.width * sx,
                      dest.height * sy},
        dest, Vector2Type{0.0f, 0.0f}, 0.0f, theme::Color{255, 255, 255, 255});
}

// How far the curve stands in from the rect's edge on this row of a radius
// band. The same arithmetic cut_corners uses, so a portal and a card round
// alike.
inline float corner_inset(float radius, int row) {
    const float dy = radius - (static_cast<float>(row) + 0.5f);
    return radius - std::sqrt(std::max(0.0f, radius * radius - dy * dy));
}

// The snapshot inside a rounded rect, and the snapshot everywhere in the
// workspace except that rect. Together they're the whole portal: the new
// layout is already drawn underneath, so going in only has to stop covering
// it, and coming out only has to cover less.
inline void draw_snapshot_inside(TextureType& tex,
                                 const model::PaneZoomTransition& t,
                                 RectangleType portal, float radius) {
    const int rad = static_cast<int>(std::ceil(radius));
    draw_snapshot_piece(
        tex, t,
        RectangleType{portal.x, portal.y + radius, portal.width,
                      std::max(0.0f, portal.height - 2 * radius)});
    for (int row = 0; row < rad; ++row) {
        const float inset = corner_inset(radius, row);
        const float w = std::max(0.0f, portal.width - 2 * inset);
        draw_snapshot_piece(
            tex, t, RectangleType{portal.x + inset, portal.y + row, w, 1.0f});
        draw_snapshot_piece(
            tex, t,
            RectangleType{portal.x + inset,
                          portal.y + portal.height - 1.0f - row, w, 1.0f});
    }
}

inline void draw_snapshot_outside(TextureType& tex,
                                  const model::PaneZoomTransition& t,
                                  RectangleType ws, RectangleType portal,
                                  float radius) {
    draw_snapshot_piece(tex, t,
                        RectangleType{ws.x, ws.y, ws.width, portal.y - ws.y});
    draw_snapshot_piece(
        tex, t,
        RectangleType{ws.x, portal.y + portal.height, ws.width,
                      ws.y + ws.height - portal.y - portal.height});
    draw_snapshot_piece(
        tex, t, RectangleType{ws.x, portal.y, portal.x - ws.x, portal.height});
    draw_snapshot_piece(tex, t,
                        RectangleType{portal.x + portal.width, portal.y,
                                      ws.x + ws.width - portal.x - portal.width,
                                      portal.height});
    const int rad = static_cast<int>(std::ceil(radius));
    for (int row = 0; row < rad; ++row) {
        const float inset = corner_inset(radius, row);
        if (inset <= 0.05f) continue;
        for (const float y :
             {portal.y + row, portal.y + portal.height - 1.0f - row}) {
            draw_snapshot_piece(tex, t,
                                RectangleType{portal.x, y, inset, 1.0f});
            draw_snapshot_piece(
                tex, t,
                RectangleType{portal.x + portal.width - inset, y, inset, 1.0f});
        }
    }
}

// The transition, over everything the shell drew and under every overlay.
// The element's own rect is the portal, so a script can measure where the
// motion actually is rather than trusting that a zoom happened.
inline void render_transition(UIContext<InputAction>& ctx, Entity& uiRoot,
                              AppComponent& app) {
    namespace M = model;
    M::PaneZoomTransition& t = app.paneZoom.transition;
    const double now = hanabi::ui_clock::now_seconds();
    if (!t.live) return;
    if (!t.running(now)) {
        t = {};
        // Sokol defers the release past the frames that read it, so the
        // portal's last frame doesn't have to be waited for here.
        SnapshotTexture& cache = snapshot_texture();
        if (cache.tex.img_id != 0) {
            const hanabi::AutoreleaseFrame pool;
            afterhours::unload_texture(cache.tex);
            cache = {};
        }
        return;
    }
    const double eased = theme::motion::house(t.progress(now));
    const M::LayoutRect portal = M::pane_zoom_portal_rect(
        t.tile, t.workspace, t.deeper ? eased : 1.0 - eased);
    const RectangleType ws = rect_of(t.workspace);
    const RectangleType at = rect_of(t.has_snapshot() ? portal : t.workspace);
    TextureType* tex = texture_for(t);
    // The draw callback runs after this system, and the transition it names
    // may have been replaced by then. It carries its own copy of the numbers
    // and the texture; the pixels themselves aren't read again.
    M::PaneZoomTransition held = t;
    held.rgba.clear();
    const double progress = t.progress(now);
    div(ctx, mk(uiRoot, 38500),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(at.width), pixels(at.height)})
            .with_absolute_position()
            .with_translate(at.x, at.y)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(10)
            .with_on_draw_fg([held, tex, ws, at, progress](RectangleType) {
                if (tex == nullptr) {
                    // No snapshot: the new root crossfades in from 55%. This
                    // renderer can't set a subtree's opacity, so the veil
                    // over it does the same work.
                    theme::Color veil = theme::canvas();
                    const double left =
                        (1.0 - theme::motion::kPaneZoomCrossFadeFrom) *
                        (1.0 - progress);
                    veil.a =
                        static_cast<unsigned char>(std::lround(left * 255.0));
                    afterhours::draw_rectangle(ws, veil);
                    return;
                }
                const float radius =
                    std::min({theme::motion::kPaneZoomPortalRadius,
                              at.width * 0.5f, at.height * 0.5f});
                if (held.deeper)
                    draw_snapshot_outside(*tex, held, ws, at, radius);
                else
                    draw_snapshot_inside(*tex, held, at, radius);
            })
            .with_debug_name(t.has_snapshot() ? "pane_zoom_portal"
                                              : "pane_zoom_crossfade"));
}

// A rounded outline at a stated width and ink, for the pinch highlight. The
// focus ring's painter owns its own stripe and strength, which is right for
// a focus ring and wrong for a gesture that's still deciding.
inline void draw_outline(RectangleType r, float radius, float width,
                         theme::Color ink) {
    const float inset = width * 0.5f;
    afterhours::draw_rectangle(
        RectangleType{r.x + radius, r.y, std::max(0.0f, r.width - 2 * radius),
                      width},
        ink);
    afterhours::draw_rectangle(
        RectangleType{r.x + radius, r.y + r.height - width,
                      std::max(0.0f, r.width - 2 * radius), width},
        ink);
    afterhours::draw_rectangle(
        RectangleType{r.x, r.y + radius, width,
                      std::max(0.0f, r.height - 2 * radius)},
        ink);
    afterhours::draw_rectangle(
        RectangleType{r.x + r.width - width, r.y + radius, width,
                      std::max(0.0f, r.height - 2 * radius)},
        ink);
    for (int corner = 0; corner < 4; ++corner) {
        const bool right = corner == 1 || corner == 2;
        const bool bottom = corner >= 2;
        const float cx = right ? r.x + r.width - radius : r.x + radius;
        const float cy = bottom ? r.y + r.height - radius : r.y + radius;
        for (int i = 0; i <= 10; ++i) {
            const double a = (static_cast<double>(i) / 10.0) * 1.5707963;
            const float dx = static_cast<float>(std::cos(a)) * (radius - inset);
            const float dy = static_cast<float>(std::sin(a)) * (radius - inset);
            afterhours::draw_circle_v(
                afterhours::vec2{cx + (right ? dx : -dx),
                                 cy + (bottom ? dy : -dy)},
                width * 0.5f, ink);
        }
    }
}

inline std::string node_name(const AppComponent& app,
                             const model::LayoutNode& node) {
    namespace M = model;
    if (node.kind == M::LayoutNode::Kind::Group)
        return node.name.empty() ? "Multiplex" : node.name;
    if (node.kind == M::LayoutNode::Kind::Panel)
        return M::tab_label_for(app, node.item);
    return "Workspace";
}

// The tile a pinch is about to dive into. Drawn over the tile so nothing
// relayouts under the fingers, firming with the gesture and naming where
// the step would land.
inline void render_preview(UIContext<InputAction>& ctx, Entity& uiRoot,
                           AppComponent& app, const model::ShellFrame& frame) {
    namespace M = model;
    const auto& preview = app.paneZoom.preview;
    const auto* window = app.layoutDocument.live_window();
    if (!preview || window == nullptr) return;
    const M::LayoutNode* node = M::layout_find(window->root, preview->node);
    const auto tile = M::shell_tile_rect(frame, *window, preview->node);
    if (node == nullptr || !tile) return;
    const double p = std::clamp(preview->progress, 0.0, 1.0);
    RectangleType r = rect_of(*tile);
    // The reference scales the whole overlay to 1.04 as the gesture firms.
    const float growX = r.width * 0.02f * static_cast<float>(p);
    const float growY = r.height * 0.02f * static_cast<float>(p);
    r = RectangleType{r.x - growX, r.y - growY, r.width + 2 * growX,
                      r.height + 2 * growY};
    theme::Color ink = theme::accent();
    ink.a = static_cast<unsigned char>(
        std::lround((theme::motion::kPinchPreviewAlphaBase +
                     theme::motion::kPinchPreviewAlphaGain * p) *
                    255.0));
    const float width =
        static_cast<float>(theme::motion::kPinchPreviewBorderBase +
                           theme::motion::kPinchPreviewBorderGain * p);
    div(ctx, mk(uiRoot, 38510),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
            .with_absolute_position()
            .with_translate(r.x, r.y)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(9)
            .with_on_draw_fg([r, width, ink](RectangleType) {
                draw_outline(r, theme::motion::kPinchPreviewRadius, width, ink);
            })
            .with_debug_name("pane_zoom_preview"));
    const std::string name = node_name(app, *node);
    const float capsuleW =
        std::clamp(static_cast<float>(name.size()) * 6.5f + 16.0f, 40.0f,
                   std::max(40.0f, r.width - 16.0f));
    const RectangleType capsule{r.x + (r.width - capsuleW) * 0.5f, r.y + 6.0f,
                                capsuleW, 18.0f};
    div(ctx, mk(uiRoot, 38511),
        ComponentConfig{}
            .with_label(name)
            .with_size(
                ComponentSize{pixels(capsule.width), pixels(capsule.height)})
            .with_absolute_position()
            .with_translate(capsule.x, capsule.y)
            .with_custom_background(theme::elevated())
            .with_border(theme::accent(), pixels(1.0f))
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CAPTION)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Center)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_corner_radius(9.0f)
            .with_render_layer(9)
            .with_debug_name("pane_zoom_preview_name"));
}

// --- The minimap ----------------------------------------------------------
//
// While zoomed, one unzoom plate in the drag band's top-right. Hovering it,
// or any zoom change for a moment, grows the map from that same corner, with
// the plate itself in the map's corner so two unzoom buttons are never on
// screen. The drawing is the document tree -- split sizes and selected tabs
// -- because unzoomed frames are stale by design and absent on a cold
// zoomed launch.

struct Minimap {
    UIContext<InputAction>& ctx;
    Entity& root;
    AppComponent& app;
    const LayoutComponent& layout;
    TabStripComponent* strip;
    const model::LayoutWindow& window;
    model::PaneZoomPath path;
    int nextId = 38600;

    void zoom_to(model::PaneZoomPath wanted) {
        request_pane_zoom(app, layout, strip, std::move(wanted));
    }

    // Two arrows stepping back toward the middle. The atlas has no glyph for
    // it, and a typed character would read as text rather than a control.
    static void draw_unzoom(RectangleType box, theme::Color ink) {
        const float cx = box.x + box.width * 0.5f;
        const float cy = box.y + box.height * 0.5f;
        for (const float s : {-1.0f, 1.0f}) {
            const afterhours::vec2 tip{cx - s * 1.5f, cy - s * 1.5f};
            afterhours::draw_line_ex(
                afterhours::vec2{cx + s * 4.5f, cy + s * 4.5f}, tip, 1.5f, ink);
            afterhours::draw_line_ex(
                tip, afterhours::vec2{tip.x + s * 4.0f, tip.y}, 1.5f, ink);
            afterhours::draw_line_ex(
                tip, afterhours::vec2{tip.x, tip.y + s * 4.0f}, 1.5f, ink);
        }
    }

    void plate(RectangleType r) {
        auto btn = button(
            ctx, mk(root, 38520),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                .with_absolute_position()
                .with_translate(r.x, r.y)
                .with_custom_background(theme::elevated())
                .with_border(theme::hairline_on(theme::elevated()),
                             pixels(1.0f))
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_render_layer(11)
                .with_on_draw_fg([](RectangleType box) {
                    draw_unzoom(box, theme::text_primary());
                })
                .with_debug_name("pane_zoom_unzoom"));
        hanabi::a11y::set_name(btn.ent(), "Zoom out one level");
        if (btn) zoom_to(model::pane_zoom_out(path, app.layoutDocument));
    }

    void tile(const model::LayoutNode& node, RectangleType r,
              bool interactive) {
        namespace M = model;
        const bool current =
            !path.nodes.empty() && node.id == path.nodes.back();
        theme::Color fill = current ? theme::accent() : theme::surface();
        if (current)
            fill.a = static_cast<unsigned char>(std::lround(0.18 * 255.0));
        const std::string name = node_name(app, node);
        const int id = nextId++;
        auto ground =
            div(ctx, mk(root, id),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                    .with_absolute_position()
                    .with_translate(r.x, r.y)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(10)
                    .with_on_draw_bg([r, fill, current](RectangleType) {
                        shell::draw_rounded(r, 5.0f, fill);
                        draw_outline(
                            r, 5.0f, current ? 2.0f : 1.0f,
                            current ? theme::accent()
                                    : theme::hairline_on(theme::elevated()));
                    })
                    .with_debug_name("pane_zoom_tile_" + node.id));
        (void) ground;
        if (r.width > 24.0f && r.height > 14.0f)
            div(ctx, mk(root, nextId++),
                ComponentConfig{}
                    .with_label(name)
                    .with_size(ComponentSize{
                        pixels(std::max(0.0f, r.width - 6.0f)), pixels(14)})
                    .with_absolute_position()
                    .with_translate(
                        r.x + 3.0f,
                        r.y + std::max(3.0f, (r.height - 14.0f) * 0.5f))
                    .with_transparent_bg()
                    .with_custom_text_color(current ? theme::text_primary()
                                                    : theme::text_secondary())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Center)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_padding(Padding{.top = pixels(0),
                                          .left = pixels(0),
                                          .bottom = pixels(0),
                                          .right = pixels(0)})
                    .with_roundness(0.0f)
                    .with_render_layer(10)
                    .with_debug_name("pane_zoom_tile_name"));
        if (!interactive) return;
        auto btn = button(
            ctx, mk(root, nextId++),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                .with_absolute_position()
                .with_translate(r.x, r.y)
                .with_transparent_bg()
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(5.0f)
                .with_render_layer(10)
                .with_debug_name("pane_zoom_tile_button_" + node.id));
        hanabi::a11y::set_name(btn.ent(), "Zoom to " + name);
        if (btn) zoom_to(M::pane_zoom_to(node.id, window));
    }

    void tree(const model::LayoutNode& node, RectangleType r,
              bool interactive) {
        namespace M = model;
        if (r.width <= 2.0f || r.height <= 2.0f) return;
        switch (node.kind) {
            case M::LayoutNode::Kind::Panel:
                tile(node, r, interactive);
                return;
            case M::LayoutNode::Kind::Unknown:
                div(ctx, mk(root, nextId++),
                    ComponentConfig{}
                        .with_size(
                            ComponentSize{pixels(r.width), pixels(r.height)})
                        .with_absolute_position()
                        .with_translate(r.x, r.y)
                        .with_custom_background(theme::surface())
                        .with_corner_radius(5.0f)
                        .with_render_layer(10)
                        .with_debug_name("pane_zoom_tile_unknown"));
                return;
            case M::LayoutNode::Kind::Tabs: {
                if (const M::LayoutNode* shown = M::layout_selected_child(node))
                    tree(*shown, r, interactive);
                return;
            }
            case M::LayoutNode::Kind::Group:
                tile(node, r, interactive);
                return;
            case M::LayoutNode::Kind::Split: {
                const bool row = node.axis == M::LayoutAxis::Row;
                const std::vector<double> sizes = M::layout_normalized_sizes(
                    node.sizes, node.children.size(), 0.0);
                const float gaps =
                    2.0f *
                    static_cast<float>(
                        std::max<std::size_t>(node.children.size(), 1) - 1);
                float at = row ? r.x : r.y;
                for (std::size_t i = 0; i < node.children.size(); ++i) {
                    const float extent =
                        std::max(0.0f, ((row ? r.width : r.height) - gaps) *
                                           static_cast<float>(sizes[i]));
                    tree(node.children[i],
                         row ? RectangleType{at, r.y, extent, r.height}
                             : RectangleType{r.x, at, r.width, extent},
                         interactive);
                    at += extent + 2.0f;
                }
                return;
            }
        }
    }

    float crumb(const std::string& name, float x, float y, bool current,
                model::PaneZoomPath wanted, const std::string& debug) {
        const float w = std::clamp(
            static_cast<float>(name.size()) * 6.0f + 6.0f, 18.0f, 96.0f);
        if (current) {
            div(ctx, mk(root, nextId++),
                ComponentConfig{}
                    .with_label(name)
                    .with_size(ComponentSize{pixels(w), pixels(16)})
                    .with_absolute_position()
                    .with_translate(x, y)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CAPTION)
                    .with_font_weight(theme::type::EMPHASIS)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name(debug));
        } else {
            auto btn =
                button(ctx, mk(root, nextId++),
                       ComponentConfig{}
                           .with_label(name)
                           .with_size(ComponentSize{pixels(w), pixels(16)})
                           .with_absolute_position()
                           .with_translate(x, y)
                           .with_transparent_bg()
                           .with_custom_text_color(theme::text_secondary())
                           .with_font_size(theme::type::CAPTION)
                           .with_alignment(TextAlignment::Left)
                           .with_text_overflow(TextOverflow::Ellipsis)
                           .with_click_activation(ClickActivationMode::Press)
                           .with_corner_radius(8.0f)
                           .with_render_layer(11)
                           .with_debug_name(debug));
            hanabi::a11y::set_name(btn.ent(), name);
            if (btn) zoom_to(std::move(wanted));
        }
        return x + w;
    }

    float separator(float x, float y) {
        div(ctx, mk(root, nextId++),
            ComponentConfig{}
                .with_label("\xe2\x80\xba")
                .with_size(ComponentSize{pixels(10), pixels(16)})
                .with_absolute_position()
                .with_translate(x, y)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_render_layer(11)
                .with_debug_name("pane_zoom_crumb_separator"));
        return x + 14.0f;
    }

    void render() {
        namespace M = model;
        if (path.nodes.empty()) return;
        const float winW = hanabi::viewport::width();
        const RectangleType plateRect{winW - 16.0f - 20.0f, 0.0f, 20.0f,
                                      layout.dragBandH};
        const float mapW = 320.0f;
        const float mapH = 10.0f + 16.0f + 8.0f + 150.0f + 10.0f;
        const RectangleType map{winW - 16.0f - mapW, 0.0f, mapW, mapH};
        const double now = hanabi::ui_clock::now_seconds();
        const bool fresh = now - app.paneZoom.changedAt <
                           theme::motion::kPaneZoomMinimapShowSeconds;
        // Hovering the plate opens the map, and the map itself keeps it open
        // -- otherwise the pointer would have to stay on 20 points to read it.
        if (afterhours::ui::is_mouse_inside(ctx.mouse.pos, plateRect))
            app.paneZoom.minimapHover = true;
        else if (app.paneZoom.minimapHover &&
                 !afterhours::ui::is_mouse_inside(ctx.mouse.pos, map))
            app.paneZoom.minimapHover = false;
        if (!fresh && !app.paneZoom.minimapHover) {
            plate(plateRect);
            return;
        }
        div(ctx, mk(root, 38530),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(map.width), pixels(map.height)})
                .with_absolute_position()
                .with_translate(map.x, map.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(10)
                .with_on_draw_bg([map](RectangleType) {
                    shell::draw_shadow(map, 12.0f, theme::shadow::kWindowCard);
                    shell::draw_rounded(map, 12.0f, theme::elevated());
                    draw_outline(map, 12.0f, 1.0f,
                                 theme::hairline_on(theme::elevated()));
                })
                .with_debug_name("pane_zoom_minimap"));
        // Breadcrumb, with the middle folded away when the path is long.
        float x = map.x + 10.0f;
        const float y = map.y + 10.0f;
        x = crumb("Workspace", x, y, false, M::PaneZoomPath{window.id, {}},
                  "pane_zoom_crumb_workspace");
        std::vector<std::size_t> shown;
        if (path.nodes.size() > 2)
            shown = {path.nodes.size() - 2, path.nodes.size() - 1};
        else
            for (std::size_t i = 0; i < path.nodes.size(); ++i)
                shown.push_back(i);
        if (path.nodes.size() > 2) {
            x = separator(x, y);
            div(ctx, mk(root, nextId++),
                ComponentConfig{}
                    .with_label("\xe2\x80\xa6")
                    .with_size(ComponentSize{pixels(16), pixels(16)})
                    .with_absolute_position()
                    .with_translate(x, y)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CAPTION)
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(0.0f)
                    .with_render_layer(11)
                    .with_debug_name("pane_zoom_crumb_more"));
            x += 16.0f;
        }
        for (const std::size_t i : shown) {
            x = separator(x, y);
            const M::LayoutNode* node =
                M::layout_find(window.root, path.nodes[i]);
            M::PaneZoomPath wanted{window.id, {}};
            wanted.nodes.assign(path.nodes.begin(), path.nodes.begin() + i + 1);
            x = crumb(node != nullptr ? node_name(app, *node) : path.nodes[i],
                      x, y, i + 1 == path.nodes.size(), wanted,
                      "pane_zoom_crumb_" + std::to_string(i));
        }
        const int deepest = std::max(M::pane_zoom_deepest(window.root),
                                     static_cast<int>(path.nodes.size()));
        const std::string depth = "L" + std::to_string(path.nodes.size()) +
                                  "/" + std::to_string(deepest);
        const float depthW = static_cast<float>(depth.size()) * 6.0f + 12.0f;
        div(ctx, mk(root, 38531),
            ComponentConfig{}
                .with_label(depth)
                .with_size(ComponentSize{pixels(depthW), pixels(16)})
                .with_absolute_position()
                .with_translate(map.x + map.width - 28.0f - depthW, y)
                .with_custom_background(theme::surface())
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(8.0f)
                .with_render_layer(11)
                .with_debug_name("pane_zoom_depth"));
        const M::LayoutNode* parent =
            path.nodes.size() >= 2
                ? M::layout_find(window.root, path.nodes[path.nodes.size() - 2])
                : nullptr;
        const M::LayoutNode& neighbourhood =
            parent == nullptr ? window.root
            : parent->kind == M::LayoutNode::Kind::Group &&
                    !parent->children.empty()
                ? parent->children.front()
                : *parent;
        tree(neighbourhood,
             RectangleType{map.x + 10.0f, map.y + 34.0f, map.width - 20.0f,
                           150.0f},
             true);
        plate(RectangleType{map.x + map.width - 20.0f, map.y, 20.0f, 20.0f});
    }
};

inline void render_minimap(UIContext<InputAction>& ctx, Entity& uiRoot,
                           AppComponent& app, const LayoutComponent& layout,
                           TabStripComponent* strip) {
    const auto* window = app.layoutDocument.live_window();
    if (window == nullptr || app.view != SmartView::Chat) return;
    Minimap map{ctx,
                uiRoot,
                app,
                layout,
                strip,
                *window,
                model::effective_pane_zoom(app)};
    map.render();
}

}  // namespace ecs::pane_zoom_views
