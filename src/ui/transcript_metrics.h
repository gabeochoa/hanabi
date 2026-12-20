#pragma once

// The transcript's geometry and bare-metadata ink, as one value.
//
// The reference doesn't scatter these numbers through its views: one metrics
// value says how a bubble pads, how far the lanes run, and how much air the
// stack spends, and the look picks which value that is. Hanabi only draws the
// default look today, but keeping the other rows here means a look lane
// switches a value rather than hunting constants through the renderer.
//
// Two numbers aren't in the reference's own source and are chosen here, on
// purpose. Its scroller lane isn't stated, so Hanabi reserves 17pt -- the
// slot its film shows, and the one that makes a 720pt pane solve to a 671pt
// column with 16pt insets. Its run header's height follows a runtime line
// height, so Hanabi takes 19pt: a 10pt label's 13pt line with 3pt either
// side, which is what the film's rhythm leaves for it.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#include "color_math.h"

namespace hanabi::transcript {

struct Metrics {
    float bubble_pad_x = 12.0f;
    float bubble_pad_y = 9.0f;
    float bubble_radius = 10.0f;
    double message_lane = 0.80;
    double thinking_lane = 0.75;
    double tool_lane = 1.0;
    float item_spacing = 6.0f;
    float bubble_breathing = 6.0f;
    float fold_label = 10.0f;
    float chevron = 9.0f;
    float table_header_pad_y = 6.0f;
    float table_cell_pad_y = 4.0f;
    float table_cell_pad_x = 8.0f;
    float timestamp = 10.0f;
    bool bare_replies = false;
};

inline constexpr Metrics kReference{};
inline constexpr Metrics kWeb{16.0f, 10.0f, 22.0f, 0.85 * 0.85, 0.75, 1.0,
                              6.0f, 5.0f, 12.0f, 9.0f, 8.0f, 8.0f, 12.0f,
                              11.0f, true};
inline constexpr Metrics kLarge{20.0f, 20.0f, 24.0f, 0.80, 0.75, 1.0,
                                6.0f, 6.0f, 10.0f, 9.0f, 6.0f, 4.0f, 8.0f,
                                10.0f, false};

inline constexpr float kHeaderBandH = 40.0f;
inline constexpr float kReadingInsetTop = 12.0f;
inline constexpr float kReadingInsetSide = 16.0f;
inline constexpr float kReadingInsetBottom = 12.0f;
inline constexpr float kScrollerLane = 17.0f;  // chosen; see the note above
inline constexpr float kRunHeaderH = 19.0f;    // chosen; see the note above
inline constexpr float kFooterGap = 2.0f;
inline constexpr float kFooterVerb = 28.0f;
inline constexpr float kFooterGlyph = 10.0f;
inline constexpr float kFooterBeside = 6.0f;
inline constexpr float kAvatarD = 20.0f;
inline constexpr float kAvatarGap = 6.0f;
inline constexpr float kAvatarTop = 6.0f;
inline constexpr float kFoldInset = 6.0f;
inline constexpr float kChevronSlot = 10.0f;
inline constexpr float kFoldSpacing = 6.0f;
inline constexpr float kToolHeaderPadY = 4.0f;
// The film's rows, not the font's nominal line: a tool card stands 29pt
// and a thinking card 27pt, each with the sheet's 4pt of padding above
// and below. Pricing either row from its type size made the whole run
// compress by 6pt a row.
inline constexpr float kToolHeaderLine = 21.0f;
inline constexpr float kToolHeaderH = kToolHeaderLine + 2.0f * kToolHeaderPadY;
inline constexpr float kThinkingHeaderH = 19.0f + 2.0f * kToolHeaderPadY;
inline constexpr double kFoldRailOpacity = 0.20;  // stamp ink over the canvas
inline constexpr float kRowCardSpacing = 2.0f;
inline constexpr double kToolHeaderFill = 0.60;
inline constexpr double kThinkingHeaderFill = 0.50;
inline constexpr float kHaloRadius = 1.5f;

// The band a reading column is solved in: the pane less the scroller's lane
// and, while it shows, the minimap rail's. The insets then live inside the
// column, which is why a narrow pane's bubbles start at 16 and not at the
// pane's edge.
inline float reading_band(float pane_w, float rail_w = 0.0f) {
    return std::max(0.0f, pane_w - kScrollerLane - rail_w);
}

// The two overlays a small pane still has to hold inside itself. The
// loading-older pill was a flat 190pt centred in the pane, which centres to
// a negative x in a narrower cell; the jump button took a hand-copied 46pt
// for the transcript's top, so it sat 6pt low normally and drifted further
// whenever a refusal banner moved that top.
inline constexpr float kLoadingPillW = 190.0f;
inline constexpr float kLoadingPillH = 30.0f;
inline float loading_pill_w(float pane_w) {
    return std::clamp(pane_w - 16.0f, 0.0f, kLoadingPillW);
}
inline float loading_pill_x(float pane_w) {
    return (pane_w - loading_pill_w(pane_w)) * 0.5f;
}
inline constexpr float kJumpButtonD = 30.0f;
inline float jump_button_x(float pane_w) {
    return std::max(4.0f, pane_w - kJumpButtonD - 24.0f);
}
inline float jump_button_y(float list_top, float list_h) {
    return std::max(list_top + 4.0f,
                    list_top + list_h - kJumpButtonD - 14.0f);
}

inline float lane(float column, double share) {
    return std::floor(column * static_cast<float>(share));
}

// A name's initials: two when the name has two words and the disc can hold
// them, one otherwise, and nothing at all for a name nobody gave us. A
// numeric token is an id, not a name, so it never becomes a letter.
inline std::string initials(std::string_view name, float side) {
    std::string out;
    bool start = true;
    for (const char c : name) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (c == ' ' || c == '-' || c == '_') {
            start = true;
            continue;
        }
        if (start && letter) {
            out.push_back(c >= 'a' ? static_cast<char>(c - 32) : c);
            if (out.size() == 2) break;
        }
        start = false;
    }
    if (side < 18.0f && out.size() > 1) out.resize(1);
    return out;
}

inline float initials_size(std::string_view letters, float side) {
    return letters.size() >= 2 && side >= 18.0f ? 9.0f : 11.0f;
}

// The disc behind those initials. The name picks the hue; the colour then
// deepens until white clears AA on it, which holds for every hue rather
// than for the hues someone happened to try.
inline theme::color::Rgb avatar_fill(std::string_view name) {
    std::uint32_t hash = 2166136261u;
    for (const unsigned char c : name) {
        hash ^= c;
        hash *= 16777619u;
    }
    const double hue = static_cast<double>(hash % 360u) / 360.0;
    return theme::color::deepened(theme::color::hsb_color(hue, 0.55, 0.72), 4.5);
}

// Bare metadata over a backdrop: no backing, and no pill. The ink moves the
// least whole percent toward black or white that clears its bar over the
// bounded shader's extremes -- AA for words, 3:1 for glyphs -- and the
// caller adds the canvas halo. On the flat canvas nothing moves.
//
// The reference states the rule and the two filed themes' answers, but not
// the bound's own arithmetic, so the shifts below are the ones that
// reproduce both filed answers exactly (the dark stamp to #E2E6EA as text
// and #B6BEC8 as an icon; the light one to #404651 and #57606F). A custom
// theme follows the same rule rather than inheriting a filed hex.
inline theme::color::Rgb metadata_ink(theme::color::Rgb ink,
                                      theme::color::Rgb canvas,
                                      bool backdrop, bool glyph = false) {
    using namespace theme::color;
    if (!backdrop) return ink;
    const bool dark = luminance(canvas) <= kDirectionFlipLuminance;
    const double shift = dark ? 0.309 : 0.267;
    const auto moved = [](Rgb c, double d) {
        return Rgb{std::clamp(c.r + d, 0.0, 1.0), std::clamp(c.g + d, 0.0, 1.0),
                   std::clamp(c.b + d, 0.0, 1.0)};
    };
    const Rgb grounds[3] = {moved(canvas, shift), moved(canvas, -shift), canvas};
    const double bar = glyph ? 3.0 : 4.5;
    const Rgb toward = dark ? kWhite : kBlack;
    for (int percent = 0; percent <= 100; ++percent) {
        const Rgb candidate = mixed(ink, toward, percent / 100.0);
        bool clears = true;
        for (const Rgb ground : grounds)
            clears = clears && contrast(candidate, ground) >= bar;
        if (clears) return candidate;
    }
    return toward;
}

}  // namespace hanabi::transcript
