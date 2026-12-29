#pragma once

// One tab's silhouette, and the theme stripe clipped to it.
//
// The reference draws these as one view for a reason: `TabChip` fills
// `drawnShape`, overlays `SessionThemeMark.bar` at the top, and then applies
// `.clipShape(drawnShape)` to the whole chip. Hanabi used to split that fact
// three ways -- afterhours rounded the fill, a fan of triangles added the
// feet, and thick diagonal lines guessed at the stripe. A line's caps don't
// know where a tab ends, so the stripe stood about seven points tall instead
// of five, crossed the rounded corners, and read as chunky dashes pasted over
// the strip instead of a pattern inside the tab.
//
// So the shape is stated once here and everything that paints a tab asks it
// for the horizontal interval on a given row. The fill, the concave feet and
// the stripe can't disagree about a corner because there's no second corner
// for one of them to use.
//
// The numbers are the preview's own (`ChromeTabShape`, `TabChip.chipShape`,
// and `DiagonalStripeBar` in SessionThemeMenu.swift):
//
//   * a selected tab takes quadratic top corners -- control point in the
//     corner itself -- and quadratic concave feet whose tangent at the tip is
//     horizontal. That last part is what lets a foot meet the pane below with
//     no step, and it's also what lets the focus ring end exactly at the tip
//     (shell_chrome.h).
//   * a flush first tab sheds the leading foot and takes the frame radius at
//     the top-left only. Its trailing corner keeps the tab radius; rounding
//     both was afterhours offering one radius per rectangle, not a design.
//   * an inactive tab keeps the chip's rounded top corners even though it
//     paints no box at rest, because the stripe is still clipped by them.
//   * the stripe is five points high, in parallelograms five wide and five
//     apart leaning at 45 degrees. The phase matters as much as the pitch:
//     the reference starts an overhang before the chip and paints the canvas
//     gap first, which leaves a stripe running from the top-left corner and
//     then one every ten points. Nothing paints between them, so a gap is the
//     tab, the hover plate or the rail exactly. The bar carries no animation
//     of its own in the reference -- it's a static `Canvas` inside the chip,
//     so it rides whatever the chip does and never crawls on its own.
//
// Afterhours doesn't antialias primitives (afterhours_gaps.md #92), and a
// five-point diagonal is exactly where that shows. Rows below are therefore
// device pixels, with the partly covered pixel at each interval end carrying
// the coverage the row's centre says it has. That's the same bargain
// `glyph::rect_aa` makes for axis-aligned strokes, and it costs a few
// rectangles a row rather than a rectangle a pixel: the covered middle of an
// interval always merges into one.

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "../ui/theme.h"

namespace ecs::tab_shape {

// SessionThemeMark.bar's default height, and DiagonalStripeBar's stripeWidth.
// Raw points in the reference: neither number goes through ChromeZoom, so a
// stripe doesn't get chunkier when the interface does.
inline constexpr float kStripeHeight = 5.0f;
inline constexpr float kStripeWidth = 5.0f;

struct Shape {
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;
    float left_radius = 0.0f, right_radius = 0.0f;
    // How far a selected tab's concave feet reach past its rect; zero for a
    // chip that has no feet. A flush leading tab keeps only the trailing one.
    float foot = 0.0f;
    bool flush_left = false;
    bool selected = false;
};

using Interval = std::pair<float, float>;

inline float clamped_radius(float radius, const Shape& s) {
    return std::clamp(radius, 0.0f,
                      std::max(0.0f, std::min(s.width * 0.5f, s.height)));
}

// How far a top corner stands in from the tab's edge, `dy` below its top.
// A selected corner is the reference's quadratic (the control point sits in
// the corner), an inactive one the circular corner hanabi already draws
// everywhere else. They differ by about a point at the middle of the curve,
// which is small, and not small enough to paint a stripe through.
inline float corner_inset(float radius, float dy, bool selected) {
    if (radius <= 0.0f || dy >= radius) return 0.0f;
    const float d = std::max(0.0f, dy);
    if (selected) {
        const float t = 1.0f - std::sqrt(d / radius);
        return radius * t * t;
    }
    const float in = radius - d;
    return radius - std::sqrt(std::max(0.0f, radius * radius - in * in));
}

// How far a concave foot reaches past the tab's edge, `up` above the seam.
// Full reach at the seam itself and nothing a foot's height above it, with
// the quadratic's horizontal tangent at the tip: the foot is already running
// along the seam when it arrives, so there's no corner at the join.
inline float foot_reach_at(float foot, float up) {
    if (foot <= 0.0f || up >= foot) return 0.0f;
    const float t = 1.0f - std::sqrt(std::max(0.0f, up) / foot);
    return foot * t * t;
}

// The tab on one row, or nothing where the row misses it.
inline std::optional<Interval> interval_at(const Shape& s, float y) {
    if (s.width <= 0.0f || s.height <= 0.0f || y < s.y || y > s.y + s.height)
        return std::nullopt;
    const float dy = y - s.y;
    const float up = s.height - dy;
    const float left_r = clamped_radius(s.left_radius, s);
    const float right_r = clamped_radius(s.right_radius, s);
    // ChromeTabShape prices the fillet against what's left under the corner,
    // so a short tab loses foot before it loses corner.
    const float foot =
        s.selected
            ? std::clamp(s.foot, 0.0f, std::max(0.0f, s.height - right_r))
            : 0.0f;
    float left = s.x + corner_inset(left_r, dy, s.selected);
    float right = s.x + s.width - corner_inset(right_r, dy, s.selected);
    // Only in the foot's own band. Above it the reach is zero, and taking
    // the wider of the two there would hand the top corners back to the rect.
    if (foot > 0.0f && up < foot) {
        if (!s.flush_left)
            left = std::min(left, s.x - foot_reach_at(foot, up));
        right = std::max(right, s.x + s.width + foot_reach_at(foot, up));
    }
    if (right <= left) return std::nullopt;
    return Interval{left, right};
}

// Where the tab meets the pane below it: foot tip to foot tip, using the same
// priced foot the fill used. The focus ring leaves this much of its top edge
// out, so its horizontal run ends where the foot's horizontal tangent begins.
inline Interval seam(const Shape& s) {
    const auto at = interval_at(s, s.y + s.height);
    return at.value_or(Interval{s.x, s.x + s.width});
}

// The stripe intervals on one row, already clipped to the tab. `unit` is one
// logical point in drawn coordinates -- 1 everywhere but a supersampled
// capture, where the box arrived scaled and a literal five wouldn't be five
// points of anything (ui/viewport.h).
template <typename Emit>
inline void stripe_intervals(const Shape& s, float y, float unit, Emit&& emit) {
    const float height = kStripeHeight * unit;
    const float width = kStripeWidth * unit;
    if (y < s.y || y > s.y + height) return;
    const auto chip = interval_at(s, y);
    if (!chip) return;
    // Down from the top, in points, so the 45 degrees doesn't depend on the
    // scale: at the top a stripe runs [0,5] and then every ten, and it walks
    // one point left for every point down until the band ends.
    const float v = (y - s.y) / unit;
    const float pitch = 2.0f * width;
    // The first stripe that can still reach the chip, rather than a walk from
    // an overhang that a clipped tab may have moved a long way from zero.
    const float first =
        std::floor((chip->first - s.x - width + v * unit) / pitch) * pitch;
    for (float start = first; s.x + start - v * unit < chip->second;
         start += pitch) {
        const float a = std::max(chip->first, s.x + start - v * unit);
        const float b =
            std::min(chip->second, s.x + start + width - v * unit);
        if (b > a) emit(Interval{a, b});
    }
}

// One interval on one device-pixel row, as at most three rectangles: the
// partly covered pixels at the ends, each with its coverage in the alpha, and
// the covered middle merged into one.
template <typename Emit>
inline void emit_row(Interval in, float row_y, float pixel, float y_coverage,
                     Emit&& emit) {
    const float first = std::floor(in.first / pixel) * pixel;
    const float last = std::floor(in.second / pixel) * pixel;
    const auto piece = [&](float x, float w, float x_coverage) {
        const float alpha = x_coverage * y_coverage;
        if (w > 0.0f && alpha > 0.004f) emit(x, row_y, w, pixel, alpha);
    };
    if (last <= first) {
        piece(first, pixel, (in.second - in.first) / pixel);
        return;
    }
    piece(first, pixel, (first + pixel - in.first) / pixel);
    piece(first + pixel, last - first - pixel, 1.0f);
    piece(last, pixel, (in.second - last) / pixel);
}

// Every device-pixel row between two y's. The sample is the centre of the
// part of the row the band actually covers, not the centre of the row, so a
// tab whose top lands halfway down a pixel doesn't borrow the curve from a
// row above itself.
template <typename Rows>
inline void each_row(float top, float bottom, float pixel, Rows&& rows) {
    if (pixel <= 0.0f || bottom <= top) return;
    for (float y = std::floor(top / pixel) * pixel; y < bottom; y += pixel) {
        const float a = std::max(y, top);
        const float b = std::min(y + pixel, bottom);
        if (b > a) rows(y, (a + b) * 0.5f, (b - a) / pixel);
    }
}

inline theme::Color with_coverage(theme::Color c, float coverage) {
    c.a = static_cast<unsigned char>(std::clamp(
        std::lround(c.a * std::clamp(coverage, 0.0f, 1.0f)), 0L, 255L));
    return c;
}

// The tab's own fill, feet included. A transparent fill draws nothing, which
// is the resting inactive tab: words and a stripe, no box.
inline void draw_fill(const Shape& s, theme::Color fill, float pixel) {
    if (fill.a == 0) return;
    each_row(s.y, s.y + s.height, pixel,
             [&](float row_y, float sample, float y_cov) {
                 const auto in = interval_at(s, sample);
                 if (!in) return;
                 emit_row(*in, row_y, pixel, y_cov,
                          [&](float x, float y, float w, float h, float a) {
                              afterhours::draw_rectangle(
                                  RectangleType{x, y, w, h},
                                  with_coverage(fill, a));
                          });
             });
}

inline void draw_stripe(const Shape& s, theme::Color ink, float pixel,
                        float unit) {
    each_row(s.y, s.y + kStripeHeight * unit, pixel,
             [&](float row_y, float sample, float y_cov) {
                 stripe_intervals(s, sample, unit, [&](Interval in) {
                     emit_row(in, row_y, pixel, y_cov,
                              [&](float x, float y, float w, float h, float a) {
                                  afterhours::draw_rectangle(
                                      RectangleType{x, y, w, h},
                                      with_coverage(ink, a));
                              });
                 });
             });
}

// A ring inside the silhouette, for a tab selected with others. It reads the
// same interval the fill does, so the corners can't square off against the
// shape under them. A shown tab leaves its bottom out: that edge is the join
// to the pane below, and a line across it would cut the tab off from its own
// content.
inline void draw_outline(const Shape& s, theme::Color ink, float pixel,
                         float thickness) {
    each_row(s.y, s.y + s.height, pixel,
             [&](float row_y, float sample, float y_cov) {
                 const auto in = interval_at(s, sample);
                 if (!in) return;
                 const bool full = sample < s.y + thickness ||
                                   (!s.selected &&
                                    sample > s.y + s.height - thickness);
                 const auto paint = [&](Interval part) {
                     if (part.second <= part.first) return;
                     emit_row(part, row_y, pixel, y_cov,
                              [&](float x, float y, float w, float h, float a) {
                                  afterhours::draw_rectangle(
                                      RectangleType{x, y, w, h},
                                      with_coverage(ink, a));
                              });
                 };
                 if (full) {
                     paint(*in);
                     return;
                 }
                 paint({in->first, std::min(in->second, in->first + thickness)});
                 paint({std::max(in->first, in->second - thickness), in->second});
             });
}

}  // namespace ecs::tab_shape
