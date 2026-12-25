#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

#include "design_tokens.h"

namespace hanabi::surface {

inline constexpr float kWindowMargin = 24.0f;
inline constexpr float kSheetCorner = theme::radius::kCardChrome;
inline constexpr float kMenuCorner = theme::radius::kPopover;
inline constexpr float kControlCorner = theme::radius::kDesignButton;
inline constexpr float kSheetPadH = 24.0f;
inline constexpr float kSheetPadV = 20.0f;
inline constexpr float kFieldH = 38.0f;
// afterhours' text_input sizes its text from the field HEIGHT (field_h * 0.5)
// only when the caller states no font size of its own. Hanabi's fields stated
// none, so 19px is what they have always drawn -- until the library's default
// changed under them (upstream f328d13 made ComponentConfig::font_size default
// to the type scale and auto-fit opt-in), which silently shrank every field's
// text from 12px of ink to 9px. State the ratio instead of inheriting it.
inline constexpr float kFieldFontRatio = 0.5f;
inline constexpr float kMenuRowH = 36.0f;
inline constexpr float kButtonH = 34.0f;
inline constexpr float kTitleH = 26.0f;
inline constexpr float kSubtitleH = 20.0f;
inline constexpr float kHeaderH = 52.0f;

struct Rect {
    float x;
    float y;
    float width;
    float height;
};

inline Rect centered(float screenW, float screenH, float wantedW,
                     float wantedH, float margin = kWindowMargin) {
    const float width = std::max(0.0f, std::min(wantedW, screenW - margin * 2.0f));
    const float height = std::max(0.0f, std::min(wantedH, screenH - margin * 2.0f));
    return Rect{(screenW - width) * 0.5f, (screenH - height) * 0.5f,
                width, height};
}

inline Rect top_centered(float screenW, float screenH, float wantedW,
                         float wantedH, float top = 88.0f,
                         float margin = kWindowMargin) {
    Rect out = centered(screenW, screenH, wantedW, wantedH, margin);
    out.y = std::clamp(top, margin, std::max(margin, screenH - margin - out.height));
    return out;
}

inline float toast_width(float screenW, std::size_t textLength,
                         bool hasAction) {
    const float desired = std::clamp(120.0f + static_cast<float>(textLength) * 6.0f +
                                         (hasAction ? 76.0f : 0.0f),
                                     280.0f, 460.0f);
    return std::max(0.0f,
                    std::min(desired, screenW - kWindowMargin * 2.0f));
}

inline bool rects_overlap(const Rect& a, const Rect& b) {
    return a.width > 0.0f && a.height > 0.0f && b.width > 0.0f &&
           b.height > 0.0f && a.x < b.x + b.width && b.x < a.x + a.width &&
           a.y < b.y + b.height && b.y < a.y + a.height;
}

struct ToastPlacement {
    Rect rect;
    // False means the bar is at its ordinary place because no place in the
    // window fits it clear of the obstacles. The caller decides what that
    // costs; this file only says it couldn't do better.
    bool clear = false;
};

// Where a toast stands when native web views hold part of the window.
//
// A subview draws above everything Hanabi paints in its rect, so a toast
// centred on a window full of pages is a toast nobody reads. Hiding the
// pages for ten seconds would be the easy answer and the wrong one: most
// windows have room somewhere -- the conversation beside a page, the
// sidebar, the band of strips above every page -- and a transient bar
// should go there instead.
//
// The candidates are the places a free rect can start: the window's edges
// and flush or just past each obstacle's sides, at the toast's own size. That set
// holds a clear placement whenever one exists, because any clear rect can
// slide left and up until it rests against an edge or an obstacle. The
// nearest one to the ordinary place wins, with vertical distance counted
// double, since a toast that slides along the bottom still reads as a
// toast and one that jumps to the top should be the last resort. The bar
// never shrinks to fit a gap. Its message would clip, and a notice nobody
// can finish reading isn't visible in any sense that matters.
inline ToastPlacement place_toast(float screenW, float screenH, Rect desired,
                                  const std::vector<Rect>& obstacles) {
    constexpr float kMarginX = 8.0f;
    constexpr float kMarginY = 12.0f;
    constexpr float kGap = 8.0f;
    const float maxX = std::max(kMarginX, screenW - kMarginX - desired.width);
    const float maxY = std::max(kMarginY, screenH - kMarginY - desired.height);
    desired.x = std::clamp(desired.x, kMarginX, maxX);
    desired.y = std::clamp(desired.y, kMarginY, maxY);

    std::vector<Rect> held;
    for (const Rect& obstacle : obstacles)
        if (obstacle.width > 0.0f && obstacle.height > 0.0f) held.push_back(obstacle);
    const auto clear = [&](const Rect& rect) {
        return std::none_of(held.begin(), held.end(), [&](const Rect& obstacle) {
            return rects_overlap(rect, obstacle);
        });
    };
    if (clear(desired)) return {desired, true};

    std::vector<float> xs{desired.x, kMarginX, maxX};
    std::vector<float> ys{desired.y, kMarginY, maxY};
    for (const Rect& obstacle : held)
        for (const float air : {0.0f, kGap}) {
            xs.push_back(obstacle.x - air - desired.width);
            xs.push_back(obstacle.x + obstacle.width + air);
            ys.push_back(obstacle.y - air - desired.height);
            ys.push_back(obstacle.y + obstacle.height + air);
        }
    ToastPlacement best{desired, false};
    double bestScore = 0.0;
    for (const float x : xs)
        for (const float y : ys) {
            const Rect rect{std::clamp(x, kMarginX, maxX),
                            std::clamp(y, kMarginY, maxY), desired.width,
                            desired.height};
            if (!clear(rect)) continue;
            const double dx = static_cast<double>(rect.x - desired.x);
            const double dy = static_cast<double>(rect.y - desired.y) * 2.0;
            const double score = dx * dx + dy * dy;
            if (!best.clear || score < bestScore) {
                best = {rect, true};
                bestScore = score;
            }
        }
    return best;
}

}  // namespace hanabi::surface
