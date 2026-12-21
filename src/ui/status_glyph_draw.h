#pragma once

// The status shapes, drawn from primitives.
//
// Drawn rather than typed or blitted, for the reasons ui/icons.h already
// gives: the UI font has no geometric shapes and a missing codepoint paints
// nothing at all, and a sprite's ink extent isn't derivable from its atlas
// rect. A drawing's extent is the arithmetic below, so a mark sized 11 here
// is 11 on screen and the slot it was given means something.
//
// One drawer for the sidebar mark, the tool row's outcome, element badges
// and link cards. Those four had four opinions about what "failed" looks
// like, and two of them had none.

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "icons.h"
#include "status_glyph.h"
#include "theme.h"
#include "viewport.h"

namespace hanabi::status_glyph {

// `size` is the mark's own extent in logical points -- a clock's diameter,
// a bang's height. `ground` is what it's actually painting on: the bang is
// antialiased by hand against it, and a filled disc knocks its check out
// in it, so the wrong ground is a visible halo either way.
inline void draw(Shape shape, float cx, float cy, float size, theme::Color c,
                 theme::Color ground) {
    const float u = viewport::px(1.0f);
    const float s = size * u;
    const float r = s * 0.5f;
    // 1.4 at the smallest sizes, because primitives don't antialias: a
    // thinner stroke doesn't get lighter, it drops to a hairline.
    const float t = (size * 0.14f < 1.3f ? 1.3f : size * 0.14f) * u;
    const auto line = [&](float x1, float y1, float x2, float y2,
                          theme::Color ink, float w) {
        afterhours::draw_line_ex(afterhours::vec2{cx + x1, cy + y1},
                                 afterhours::vec2{cx + x2, cy + y2}, w, ink);
    };
    const auto ring = [&](float rad, float w) {
        afterhours::draw_ring_segment(cx, cy, rad - w, rad, 0.0f, 360.0f, 32,
                                      c);
    };
    const auto disc = [&](float x, float y, float rad, theme::Color ink) {
        afterhours::draw_ring_segment(cx + x, cy + y, 0.0f, rad, 0.0f, 360.0f,
                                      28, ink);
    };
    const auto check = [&](float k, theme::Color ink, float w) {
        line(-0.30f * s * k, 0.02f * s * k, -0.08f * s * k, 0.24f * s * k, ink,
             w);
        line(-0.08f * s * k, 0.24f * s * k, 0.32f * s * k, -0.26f * s * k, ink,
             w);
    };
    const auto cross = [&](float k, float w) {
        const float a = 0.22f * s * k;
        line(-a, -a, a, a, c, w);
        line(a, -a, -a, a, c, w);
    };
    switch (shape) {
        case Shape::CheckCircle:
            ring(r, t);
            check(0.82f, c, t);
            return;
        case Shape::DiscCheck:
            disc(0.0f, 0.0f, r, c);
            check(0.82f, ground, t * 1.15f);
            return;
        case Shape::InfoCircle:
            ring(r, t);
            disc(0.0f, -0.24f * s, t * 0.72f, c);
            line(0.0f, -0.08f * s, 0.0f, 0.28f * s, c, t);
            return;
        case Shape::Clock:
            ring(r, t);
            line(0.0f, 0.0f, 0.0f, -0.30f * s, c, t);
            line(0.0f, 0.0f, 0.22f * s, 0.14f * s, c, t);
            return;
        case Shape::XCircle:
            ring(r, t);
            cross(0.92f, t);
            return;
        case Shape::SlashCircle: {
            ring(r, t);
            const float a = r * 0.72f;
            line(-a, a, a, -a, c, t);
            return;
        }
        case Shape::Ring:
            ring(r, t);
            return;
        case Shape::Question: {
            // The hook, the stem it lands on, and the tittle. Angles run
            // clockwise from three o'clock, so the arc starts just below
            // nine, goes over the top, and stops at 430 -- seventy degrees
            // past three, where it can turn back to the centre.
            const float ay = cy - 0.20f * s;
            const float outer = 0.31f * s;
            const float w = t * 1.25f;
            afterhours::draw_ring_segment(cx, ay, outer - w, outer, 175.0f,
                                          430.0f, 28, c);
            const float mid = outer - w * 0.5f;
            // cos/sin of seventy degrees, where the arc stopped.
            const float ex = cx + mid * 0.342f;
            const float ey = ay + mid * 0.940f;
            afterhours::draw_line_ex(afterhours::vec2{ex, ey},
                                     afterhours::vec2{cx, cy + 0.10f * s}, w,
                                     c);
            afterhours::draw_line_ex(afterhours::vec2{cx, cy + 0.08f * s},
                                     afterhours::vec2{cx, cy + 0.20f * s}, w,
                                     c);
            disc(0.0f, 0.42f * s, w * 0.62f, c);
            return;
        }
        case Shape::Bang: {
            // Axis-aligned, so it takes the composited fringe: measured by
            // per-pixel coverage on the reference, a 1.95 stroke over its
            // tittle, scaled here to whatever height the caller asked for.
            const float k = s / (13.0f * u);
            const float half = 1.95f * 0.5f * u * k;
            glyph::rect_aa(cx - half, cy - 5.5f * u * k, cx + half,
                           cy + 2.46f * u * k, c, ground);
            glyph::rect_aa(cx - half, cy + (5.26f - 1.14f) * u * k, cx + half,
                           cy + (5.26f + 1.14f) * u * k, c, ground);
            return;
        }
        case Shape::Check:
            check(1.25f, c, t * 1.2f);
            return;
        case Shape::Cross:
            cross(1.6f, t * 1.2f);
            return;
        case Shape::Dot:
            disc(0.0f, 0.0f, r, c);
            return;
        case Shape::Dial:
            // 290 degrees of ink with the gap centred just clockwise of
            // straight up, measured off every running row in the reference
            // capture. The gap in the lower left read as a hook.
            afterhours::draw_ring_segment(cx, cy, r - 1.3f * u, r, -49.0f,
                                          240.0f, 32, c);
            return;
        case Shape::Bars: {
            const float half = t * 0.62f;
            const float gap = 0.18f * s;
            glyph::rect_aa(cx - gap - half, cy - r * 0.82f, cx - gap + half,
                           cy + r * 0.82f, c, ground);
            glyph::rect_aa(cx + gap - half, cy - r * 0.82f, cx + gap + half,
                           cy + r * 0.82f, c, ground);
            return;
        }
        case Shape::Snowflake: {
            constexpr float kSin60 = 0.8660254f;
            line(0.0f, -r, 0.0f, r, c, t);
            line(-r * kSin60, -r * 0.5f, r * kSin60, r * 0.5f, c, t);
            line(-r * kSin60, r * 0.5f, r * kSin60, -r * 0.5f, c, t);
            return;
        }
    }
}

// The dot grid and the ellipsis, in one muted ink. The pulse moves a
// dot's radius a little rather than its colour, because a primitive
// can't alpha-blend here and the caller would otherwise have to name
// the ground under every live row.
inline void draw_dots(const DotCentre* centres, std::size_t n, float cx,
                      float cy, float radius, theme::Color c, double seconds,
                      bool reduce_motion = false) {
    const float u = viewport::px(1.0f);
    for (std::size_t i = 0; i < n; ++i) {
        const float r = radius * (0.78f + 0.44f * dot_pulse(centres[i], seconds, reduce_motion));
        const float x = cx + centres[i].x * u;
        const float y = cy + centres[i].y * u;
        // A 2pt dot has no antialiasing to hide behind: the polygon came
        // out as a 2x1 dash whenever its centre landed on a pixel edge,
        // so the grid read as dashes in every 1x capture. Below a pixel
        // and a half of radius the dot snaps to the whole pixels it
        // covers; a retina window, where the same dot is 4px across,
        // still gets the circle.
        if (r * u <= 1.5f) {
            const float d = std::max(2.0f, std::round(2.0f * r * u));
            afterhours::draw_rectangle(
                RectangleType{std::round(x - d * 0.5f),
                              std::round(y - d * 0.5f), d, d},
                c);
            continue;
        }
        afterhours::draw_ring_segment(x, y, 0.0f, r * u, 0.0f, 360.0f, 16, c);
    }
}
inline void draw_dot_grid(float cx, float cy, theme::Color c, double seconds,
                          bool reduce_motion = false) {
    draw_dots(kDotGrid, 9, cx, cy, kDotGridRadius, c, seconds, reduce_motion);
}
inline void draw_ellipsis(float cx, float cy, theme::Color c, double seconds,
                          bool reduce_motion = false) {
    draw_dots(kEllipsis, 3, cx, cy, kEllipsisRadius, c, seconds, reduce_motion);
}
inline void draw_banner_ellipsis(float cx, float cy, theme::Color c,
                                 double seconds, bool reduce_motion = false) {
    draw_dots(kBannerEllipsis, 3, cx, cy, kBannerEllipsisRadius, c, seconds,
              reduce_motion);
}

// The one spinner: a quiet track with an accent arc travelling it. Frames
// aren't the problem here -- a pending future already buys the periodic
// cadence, and an element spinner on screen now asks for the same -- so
// the drawing only has to read a clock that moves between them.
inline void draw_spinner(float cx, float cy, float radius, theme::Color ink,
                         theme::Color ground, double seconds,
                         bool reduce_motion = false) {
    const float u = viewport::px(1.0f);
    const float r = radius * u;
    const float t = (radius * 0.22f < 1.6f ? 1.6f : radius * 0.22f) * u;
    const theme::Color track = theme::over(
        theme::Color{ink.r, ink.g, ink.b, 46}, ground);
    afterhours::draw_ring_segment(cx, cy, r - t, r, 0.0f, 360.0f, 36, track);
    const float a = spinner_angle(seconds, reduce_motion);
    afterhours::draw_ring_segment(cx, cy, r - t, r, a,
                                  a + kSpinnerArcDegrees, 24, ink);
}

}  // namespace hanabi::status_glyph
