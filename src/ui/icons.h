#pragma once

// Chrome icon system — Lucide (ISC) spritesheet.
//
// One monochrome (white on transparent) PNG atlas lives at
// resources/icons/icons.png; scripts/gen_icons.py generates it + the
// name->rect table in icons_atlas.h. We load the ONE texture lazily on first
// draw and blit each icon's sub-rect via draw_texture_pro, tinting with a theme
// color so the same sheet works for any theme. Everything routes through
// icon(name) so a future swap (e.g. native SF Symbols) is localized here.
//
// Fallback: if the atlas fails to load (missing file / GPU pool exhausted),
// draw_icon_fg falls back to painting the caller-supplied unicode glyph as
// text, so chrome never disappears or crashes. Callers pass both the icon name
// and the legacy glyph; whichever path is available wins (atlas preferred).

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <afterhours/src/plugins/files.h>

#include "icons_atlas.h"
#include "../util/autorelease.h"
#include "decode_to_fit.h"
#include "pin_geometry.h"
#include "theme.h"
#include "viewport.h"

// Pull in the sokol draw helpers (draw_texture_pro / load_texture / TextureType)
// the same way theme.h does (drawing_helpers.h is included transitively there,
// but include it explicitly so this header is self-contained).
#include <afterhours/src/drawing_helpers.h>

namespace hanabi::icons {

// Look up an icon's source rect in the atlas by hanabi-neutral name.
// Returns nullopt if the name is unknown (lets callers fall back to text).
inline std::optional<RectangleType> src_rect(std::string_view name) {
    for (const auto& e : kAtlas) {
        if (e.name == name)
            return RectangleType{e.x, e.y, e.w, e.h};
    }
    return std::nullopt;
}

// Lazily-loaded singleton atlas texture. Loaded on first draw (needs a live GPU
// context, which exists during rendering, not necessarily at preload time).
// state: 0 = untried, 1 = loaded ok, 2 = failed (don't retry every frame).
//
// NOTE (afterhours gap): sokol_gl's default pipeline has alpha blending
// DISABLED, and draw_texture_pro does not enable it, so a white-on-transparent
// atlas would blit its transparent (rgb=0,a=0) pixels as opaque black squares.
// We work around it purely in app code by creating ONE blend-enabled sgl
// pipeline and pushing it around the blit. See afterhours_gaps.md.
struct AtlasTexture {
    TextureType tex{};
    int state = 0;
    sgl_pipeline blend_pip{};
    bool blend_pip_ready = false;
    bool blend_pip_tried = false;

    static AtlasTexture& get() {
        static AtlasTexture inst;
        return inst;
    }

    // A pipeline with standard src-alpha over blending, created once.
    sgl_pipeline blend_pipeline() {
        if (!blend_pip_tried) {
            blend_pip_tried = true;
            sg_pipeline_desc pd{};
            pd.colors[0].blend.enabled = true;
            pd.colors[0].blend.src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA;
            pd.colors[0].blend.dst_factor_rgb =
                SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            pd.colors[0].blend.src_factor_alpha = SG_BLENDFACTOR_ONE;
            pd.colors[0].blend.dst_factor_alpha =
                SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            blend_pip = sgl_make_pipeline(&pd);
            // sokol's pipeline pool is 64 and the consumer cannot size it
            // (#210). An exhausted pool returns SG_INVALID_ID, and binding
            // that is not a no-op -- sgl validates and complains, per draw.
            // Marking the pipeline "ready" whatever came back is the same
            // unbounded-pool assumption reject_if_unsamplable exists to
            // remove, one object type over. An invalid id leaves ready false
            // and the caller falls back to sgl's default pipeline: icons blit
            // without the blend, which is visibly wrong rather than a
            // validation storm.
            blend_pip_ready = (blend_pip.id != SG_INVALID_ID);
            if (!blend_pip_ready) blend_pip = sgl_pipeline{};
        }
        return blend_pip;
    }

    // Returns a pointer to a valid texture, or nullptr if unavailable.
    TextureType* ensure() {
        if (state == 1)
            return &tex;
        if (state == 2)
            return nullptr;
        // First attempt.
        //
        // Its own pool, not the caller's. load_texture hands back autoreleased
        // Metal descriptors (~113 bytes a load, measured), and this is reached
        // both from inside a frame loop -- where the frame's pool would cover
        // it -- and from the pre-warm, which runs before any frame exists.
        // scripts/check_autorelease.py enforces the same rule everywhere.
        const hanabi::AutoreleaseFrame texPool;
        const std::string path =
            afterhours::files::get_resource_path("icons", "icons.png").string();
        tex = afterhours::load_texture(path.c_str());
        // `width > 0 && height > 0` is exactly the test afterhours_gaps.md
        // #210 says cannot be trusted: load_texture_from_pixels checks
        // sg_make_image and sg_make_view and NOT sg_make_sampler, so past
        // sokol's 64th sampler a texture comes back with the FILE's
        // dimensions, a valid image, a valid view and sampler_id 0 -- and
        // every "did this load?" test in the app reads that as yes. The
        // texture cache routes every image through
        // decode_to_fit::detail::reject_if_unsamplable for that reason; the
        // icon atlas did not, because it is one texture loaded once at
        // pre-warm and could not plausibly be the 61st. "Could not plausibly"
        // is the assumption the gap is about, so it goes through the same
        // seam. (The other one here is blend_pipeline(), below.)
        hanabi::decode_to_fit::detail::reject_if_unsamplable(tex);
        if (tex.width > 0.0f && tex.height > 0.0f) {
            state = 1;
            return &tex;
        }
        state = 2;  // failed; fall back to text glyphs from here on
        return nullptr;
    }
};

// Build an on_draw_fg callback that blits `name` centered inside the widget
// rect, tinted `color`, scaled to `draw_px` (square). If the atlas can't load
// or the name is unknown, falls back to drawing `fallback_glyph` as centered
// text so chrome is never blank.
//
// `y_bias` nudges the blit vertically (negative = up). Text labels sit a hair
// ABOVE the geometric center of a tall row slot (cap-height vs slot height), so
// a small negative bias optically centers an icon against an adjacent label.
//
// Usage: attach via .with_on_draw_fg(icons::draw_fg("gear", "\xe2\x9a\x99",
//        theme::text_secondary(), 16.f));
// `x_anchor` < 0 centres the glyph (the default). >= 0 pins its LEFT edge
// that many logical px in from the widget's left, for a glyph that leads a
// labelled row (the settings pane list, the way the reference draws it)
// rather than filling a square button of its own.
inline std::function<void(RectangleType)>
draw_fg(std::string name, std::string fallback_glyph, theme::Color color,
        float draw_px = 16.0f, float y_bias = 0.0f, float x_anchor = -1.0f) {
    auto rect = src_rect(name);
    return [name = std::move(name), fallback_glyph = std::move(fallback_glyph),
            color, draw_px, y_bias, x_anchor, rect](RectangleType widget) {
        TextureType* atlas = AtlasTexture::get().ensure();
        if (atlas != nullptr && rect.has_value()) {
            // Center a draw_px x draw_px blit inside the widget rect. The
            // rect arrives already scaled by afterhours; the sprite's own size
            // and optical bias are literals it never sees, so they are scaled
            // here (viewport::px, a no-op at ui_scale 1).
            const float d = viewport::px(draw_px);
            RectangleType dest{
                x_anchor < 0.0f ? widget.x + (widget.width - d) * 0.5f
                                : widget.x + viewport::px(x_anchor),
                widget.y + (widget.height - d) * 0.5f + viewport::px(y_bias),
                d, d};
            // Push a blend-enabled pipeline so the atlas' transparent pixels
            // don't blit as opaque black (sgl's default pipeline has blending
            // off — see the AtlasTexture note / afterhours_gaps.md).
            sgl_push_pipeline();
            sgl_load_pipeline(AtlasTexture::get().blend_pipeline());
            afterhours::draw_texture_pro(*atlas, *rect, dest,
                                         Vector2Type{0.f, 0.f}, 0.f,
                                         color);
            sgl_pop_pipeline();
            return;
        }
        // Fallback: draw the legacy unicode glyph as centered text. Uses the
        // backend text path (guarded internally against a missing font/context)
        // so a failed atlas never crashes or leaves chrome blank.
        //
        // TODO(icon-atlas): a fallback firing here means `name` has NO sprite in
        // the Lucide atlas (src/ui/icons_atlas.h) and we're drawing a stand-in
        // unicode glyph. Every fallback is a sprite we still owe. As of the
        // Phase H sweep, all chrome icons — including "close" and "archive" —
        // have real Lucide sprites; there are no known-missing sprites today.
        // CONVENTION: whenever you call draw_fg() with a name that isn't in the
        // atlas, add a `// TODO(icon-atlas): <name> sprite missing` at the call
        // site so we can come back and cut the real Lucide sprite.
        if (!fallback_glyph.empty()) {
            const float fpx = viewport::px(draw_px);
            afterhours::draw_text(
                fallback_glyph.c_str(),
                widget.x + widget.width * 0.5f - fpx * 0.5f,
                widget.y + widget.height * 0.5f - fpx * 0.5f +
                    viewport::px(y_bias),
                fpx, color);
        }
    };
}

// Immediate-mode variant of draw_fg: blit `name` centered on a point (cx, cy)
// at `px` square, tinted `color`. For callers that draw glyphs at a geometric
// center (e.g. the sidebar's per-row status-glyph slot) rather than inside a
// widget rect. Returns true if the sprite was blitted; false if the atlas/name
// was unavailable (so the caller can fall back to a drawn shape). Uses the same
// blend-enabled pipeline as draw_fg so transparent atlas pixels don't blit as
// opaque black (see afterhours_gaps.md #13/#15).
inline bool draw_at(std::string_view name, float cx, float cy, float px,
                    theme::Color color) {
    auto rect = src_rect(name);
    TextureType* atlas = AtlasTexture::get().ensure();
    if (atlas == nullptr || !rect.has_value()) return false;
    const float d = viewport::px(px);
    RectangleType dest{cx - d * 0.5f, cy - d * 0.5f, d, d};
    sgl_push_pipeline();
    sgl_load_pipeline(AtlasTexture::get().blend_pipeline());
    afterhours::draw_texture_pro(*atlas, *rect, dest, Vector2Type{0.f, 0.f},
                                 0.f, color);
    sgl_pop_pipeline();
    return true;
}

}  // namespace hanabi::icons

// Small vector marks the UI font cannot draw. Roboto has no arrows, no
// geometric-shape block and no box-drawing block, and a codepoint it lacks is
// rendered as NOTHING — no tofu box, no warning — so a label that leans on one
// silently loses it (afterhours_gaps.md #48). Anything shaped is drawn here
// instead of typed.
namespace hanabi::glyph {

// A disclosure chevron: pointing DOWN when open, RIGHT when collapsed.
//
// Two STROKES, not a filled triangle. It was a triangle, and the difference is
// not subtle at a glance: measured off the reference, its chevron is 8x5 with
// a ~1.5px stroke and open space inside it, where a filled triangle of the
// same extent puts twice the ink on screen and reads as a play button.
//
// The proportions come from that measurement -- 8 wide by 5 tall, so the
// half-height is 0.7 of the half-width, and `halfExtent` keeps meaning the
// half-WIDTH so every existing caller's number still means what it did.
inline void chevron(RectangleType rect, bool collapsed, theme::Color c,
                    float halfExtent = 3.6f) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    const float w = viewport::px(halfExtent);
    const float h = viewport::px(halfExtent * 0.7f);
    // 1.6, because afterhours does not antialias primitives (gaps.md #92): a
    // thinner stroke drops to a hairline of hard-edged pixels rather than
    // getting lighter, which is what a vector renderer would do.
    const float t = viewport::px(1.6f);
    if (collapsed) {
        afterhours::draw_line_ex(afterhours::vec2{cx - h, cy - w},
                                 afterhours::vec2{cx + h, cy}, t, c);
        afterhours::draw_line_ex(afterhours::vec2{cx + h, cy},
                                 afterhours::vec2{cx - h, cy + w}, t, c);
    } else {
        afterhours::draw_line_ex(afterhours::vec2{cx - w, cy - h},
                                 afterhours::vec2{cx, cy + h}, t, c);
        afterhours::draw_line_ex(afterhours::vec2{cx, cy + h},
                                 afterhours::vec2{cx + w, cy - h}, t, c);
    }
}

// An upward send arrow: a stem with a solid head, centred in `rect`. Roboto
// has no U+2191, so a typed one paints nothing at all (afterhours_gaps.md
// #48) — the composer's circular send button draws this instead of labelling
// itself. `extent` is the arrow's half-height.
// A stop mark: the square inside the reference's `stop.circle.fill`, drawn in the
// button's ink over its filled circle.
inline void envelope(RectangleType rect, theme::Color c, bool open, float halfW = 6.0f) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    const float w = viewport::px(halfW);
    const float h = viewport::px(halfW * 0.7f);
    const float t = viewport::px(1.4f);
    const float top = open ? cy - h + viewport::px(2.0f) : cy - h;
    afterhours::draw_line_ex(afterhours::vec2{cx - w, top}, afterhours::vec2{cx + w, top}, t, c);
    afterhours::draw_line_ex(afterhours::vec2{cx - w, top}, afterhours::vec2{cx - w, cy + h}, t, c);
    afterhours::draw_line_ex(afterhours::vec2{cx + w, top}, afterhours::vec2{cx + w, cy + h}, t, c);
    afterhours::draw_line_ex(afterhours::vec2{cx - w, cy + h}, afterhours::vec2{cx + w, cy + h}, t, c);
    if (open) {
        afterhours::draw_line_ex(afterhours::vec2{cx - w, top}, afterhours::vec2{cx, cy - h - viewport::px(1.5f)}, t, c);
        afterhours::draw_line_ex(afterhours::vec2{cx, cy - h - viewport::px(1.5f)}, afterhours::vec2{cx + w, top}, t, c);
    } else {
        afterhours::draw_line_ex(afterhours::vec2{cx - w, top}, afterhours::vec2{cx, cy + viewport::px(1.0f)}, t, c);
        afterhours::draw_line_ex(afterhours::vec2{cx, cy + viewport::px(1.0f)}, afterhours::vec2{cx + w, top}, t, c);
    }
}

inline void stop_square(RectangleType rect, theme::Color c, float extent = 3.5f) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    const float e = viewport::px(extent);
    afterhours::draw_rectangle(RectangleType{cx - e, cy - e, 2.0f * e, 2.0f * e}, c);
}

inline void arrow_up(RectangleType rect, theme::Color c, float extent = 4.5f,
                     float thickness = 1.6f) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    const float e = viewport::px(extent);
    const float top = cy - e;
    const float bot = cy + e;
    const float head = e * 0.95f;  // half-width of the arrowhead
    afterhours::draw_line_ex(afterhours::vec2{cx, top + head * 0.4f},
                             afterhours::vec2{cx, bot},
                             viewport::px(thickness), c);
    afterhours::draw_triangle(afterhours::vec2{cx - head, top + head},
                              afterhours::vec2{cx + head, top + head},
                              afterhours::vec2{cx, top}, c);
}

// A STEER mark: a stem that rises and turns right into a solid head.
//
// Send and Steer are the same button in two moods -- one starts a turn, the
// other redirects one already running -- so the two marks are deliberately the
// same drawing with one difference: the stem bends. Read together they say
// "up" and "up, then somewhere else", which is what steering an agent is. A
// steering WHEEL was the other candidate and is worse at 10px: a ring with
// three spokes is mush at this size, and it is a metaphor about cars rather
// than about the thing on screen.
//
// Drawn and not blitted, like every other mark in this namespace, and here
// that buys something specific: gap #114 -- a sprite's rendered INK extent is
// not derivable from its atlas rect and its draw_px, so every icon is sized by
// build-measure-repeat. A drawing's extent is the arithmetic below, exact and
// checkable without a screenshot, which is what let the send arrow and this
// share a centre to the pixel rather than to a measurement.
//
// `extent` is the mark's half-height, the same parameter arrow_up takes and
// the same default, so the two occupy the same box in the same button.
inline void steer(RectangleType rect, theme::Color c, float extent = 4.5f,
                  float thickness = 1.6f) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    const float e = viewport::px(extent);
    const float t = viewport::px(thickness);
    const float head = e * 0.95f;  // half-height of the arrowhead
    // The bend sits at 40% of the height from the top, which is where the
    // corner has room for a full-width head above it and a stem below it that
    // still reads as a stem.
    const float bendY = cy - e * 0.2f;
    // The stem is drawn from the FOOT to the bend and then across, and the two
    // strokes overlap by half a thickness at the corner. Without the overlap
    // afterhours' un-antialiased line ends leave a notch at the join (#92):
    // two butt caps meeting at a right angle miss the corner pixel.
    const float half = t * 0.5f;
    afterhours::draw_line_ex(afterhours::vec2{cx - e * 0.6f, cy + e},
                             afterhours::vec2{cx - e * 0.6f, bendY - half}, t,
                             c);
    afterhours::draw_line_ex(afterhours::vec2{cx - e * 0.6f - half, bendY},
                             afterhours::vec2{cx + e * 0.25f, bendY}, t, c);
    // The head points RIGHT off the end of the crossbar: redirect, not send.
    afterhours::draw_triangle(afterhours::vec2{cx + e * 0.25f, bendY - head},
                              afterhours::vec2{cx + e * 0.25f, bendY + head},
                              afterhours::vec2{cx + e, bendY}, c);
}

// A radio mark: a ring, filled when it is the current choice. Drawn rather
// than typed for the same reason the chevron is — the font has no geometric
// shapes, and a missing codepoint paints nothing at all.
inline void radio(RectangleType rect, bool selected, theme::Color c,
                  float radius = 4.0f) {
    const float cx = rect.x + rect.width * 0.5f;
    const float cy = rect.y + rect.height * 0.5f;
    const float r = viewport::px(radius);
    afterhours::draw_ring(cx, cy, r - viewport::px(1.0f), r, 24, c);
    if (selected)
        afterhours::draw_circle(static_cast<int>(cx), static_cast<int>(cy),
                                r - viewport::px(2.0f), c);
}

// An axis-aligned rectangle with fractional edges, antialiased by hand.
//
// afterhours does not antialias primitives (afterhours_gaps.md #92), so a
// 1.95px-wide stroke rasterizes to one hard column (half the reference's ink)
// or two (a third over) — and the reference's own is 0.44 / 0.97 / 0.50 across
// three columns. Neither hard answer is that shape.
//
// A partly covered pixel is only a colour, though: over a KNOWN flat
// background it composites to bg + c*(fg-bg). Coverage of an axis-aligned
// rectangle is separable — cov(x,y) = fx(x)*fy(y) — so the whole thing is at
// most nine solid rectangles: three column bands by three row bands.
//
// It works here and only here because what is behind these glyphs is one flat
// colour. Anything over a gradient, an image or another widget's fill has to
// go back to hard edges.
inline void rect_aa(float x0, float y0, float x1, float y1, theme::Color fg,
                    theme::Color bg) {
    struct Band {
        float lo, hi, cov;
    };
    auto split = [](float a, float b, Band out[3]) {
        const int i0 = static_cast<int>(std::floor(a));
        const int i1 = static_cast<int>(std::ceil(b));
        int n = 0;
        if (i1 - i0 == 1) {
            out[n++] = {a, b, b - a};
            return n;
        }
        if (a > static_cast<float>(i0))
            out[n++] = {static_cast<float>(i0), static_cast<float>(i0 + 1),
                        static_cast<float>(i0 + 1) - a};
        const float bodyLo = std::ceil(a), bodyHi = std::floor(b);
        if (bodyHi > bodyLo) out[n++] = {bodyLo, bodyHi, 1.0f};
        if (b < static_cast<float>(i1))
            out[n++] = {static_cast<float>(i1 - 1), static_cast<float>(i1),
                        b - static_cast<float>(i1 - 1)};
        return n;
    };
    Band cols[3], rows[3];
    const int nc = split(x0, x1, cols), nr = split(y0, y1, rows);
    for (int r = 0; r < nr; ++r) {
        for (int c = 0; c < nc; ++c) {
            const float k = cols[c].cov * rows[r].cov;
            if (k <= 0.004f) continue;
            const theme::Color mix{
                static_cast<unsigned char>(bg.r + k * (fg.r - bg.r)),
                static_cast<unsigned char>(bg.g + k * (fg.g - bg.g)),
                static_cast<unsigned char>(bg.b + k * (fg.b - bg.b)), 255};
            afterhours::draw_rectangle(
                RectangleType{cols[c].lo, rows[r].lo, cols[c].hi - cols[c].lo,
                              rows[r].hi - rows[r].lo},
                mix);
        }
    }
}

// The search row's filter affordance: three horizontal rules, decreasing.
//
// This is SF Symbols' `line.3.horizontal.decrease`, which the reference app names in as
// many words -- `SidebarColumn.searchRow`'s Menu label is
// `Image(systemName: "line.3.horizontal.decrease")`. hanabi drew Lucide's
// `sliders-horizontal` instead: the same three rules with a knob riding each
// one, which is a settings control, not a filter. Lucide's own `list-filter`
// is not a substitute either -- its bars run 18/10/4 where the reference's run
// 12/10/7, so its bottom rule is half the length it should be.
//
// Every number is measured off `ref/02_thread.png` at half coverage: rules 12,
// 10 and 7 wide, ~1.3px thick, centred on one x, at a 3.25px pitch.
inline void filter_rules(RectangleType rect, theme::Color c, theme::Color bg) {
    const float u = viewport::px(1.0f);
    const float cx = rect.x + rect.width * 0.5f;
    // The reference's stack is centred 0.65px above the affordance's own
    // middle. Measured, not chosen: its three rules sit at y279.1, 282.4 and
    // 285.6 in a 20px box whose centre is y283.
    const float cy = rect.y + rect.height * 0.5f - 0.65f * u;
    const float pitch = 3.25f * u;
    const float t = 1.3f * u;
    const float w[3] = {12.0f * u, 10.0f * u, 7.0f * u};
    for (int i = 0; i < 3; ++i) {
        const float yc = cy + static_cast<float>(i - 1) * pitch;
        rect_aa(cx - w[i] * 0.5f, yc - t * 0.5f, cx + w[i] * 0.5f,
                yc + t * 0.5f, c, bg);
    }
}

// A pushpin, for a pinned tab. Roboto has no pin codepoint and a missing one
// paints NOTHING (gap #48), so the mark is drawn: a round head, a shaft down
// from it, and a short crossbar where the head meets the shaft.
inline void pin(RectangleType rect, theme::Color c, float scale = 1.0f) {
    // Thumbtack in profile: flat cap, narrow shaft, wide flange, needle. A 6x10
    // mark hung from the rect's top-left.
    //
    // Re-traced against `ref/01_home.png` at x295..302, y44..54, by thresholding
    // the reference's coverage at half rather than by eye -- squinting at an
    // intensity ramp read the widest row as 8 wide when the two outer columns
    // are 29 and 35 above background, a third of a covered pixel. The half-
    // coverage silhouette is 6 / 4 / 6 / 4 / 2: a cap, a shaft, a flange, the
    // flange's taper, a needle.
    //
    // What was here drew the shaft 2 wide and hung it off the cap's LEFT half
    // (x+1 of a 6-wide cap), so the mark leaned, and it had no taper. Four wide
    // and centred is both the reference's shape and a pushpin's.
    const float u = viewport::px(1.0f);
    for (const auto& b : pin_geometry::rects(pin_geometry::Box{rect.x, rect.y, rect.width, rect.height}, u, scale))
        afterhours::draw_rectangle(RectangleType{b.x, b.y, b.w, b.h}, c);
}

}  // namespace hanabi::glyph
