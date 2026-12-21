#pragma once

// Fit to pane: the reading column grows with its pane (the reference's
// ReadingColumnRule, D123456789, now its default Transcript width). The column
// is the whole pane up to 768, never narrower than Comfortable draws it, then
// takes three quarters of every point the pane gains, up to 1280:
//
//     column = min(pane, 0.75 * pane + 192, 1280)
//
// A 1000 pane gets 942 (29 either side), a 1280 pane 1152, and anything past
// about 1451 stops at 1280. Pure.
//
// The composer dock takes the pane width either way. Hanabi's capsule still
// follows this column, and separating it belongs with the dock itself rather
// than with a width constant quietly widening a capsule.

#include <algorithm>
#include <cmath>

namespace hanabi::reading_column {

inline constexpr float kFloor = 768.0f;
inline constexpr float kSlope = 0.75f;
inline constexpr float kCap = 1280.0f;

// A Labs slider moves only Fit's cap, from 1024 to 1920 in 32pt stops. The
// model lives here so the settings row can't invent its own range.
inline constexpr float kCapMin = 1024.0f;
inline constexpr float kCapMax = 1920.0f;
inline constexpr float kCapStep = 32.0f;
inline constexpr float kComfortable = 768.0f;
inline constexpr float kWide = 1024.0f;

inline float snapped_cap(float cap) {
    const float held = std::clamp(cap, kCapMin, kCapMax);
    return kCapMin +
           std::round((held - kCapMin) / kCapStep) * kCapStep;
}

inline float fit(float pane, float cap = kCap) {
    if (pane <= 0.0f) return 0.0f;
    return std::max(0.0f, std::min({pane, kSlope * pane + (1.0f - kSlope) * kFloor,
                                    snapped_cap(cap)}));
}

// Fixed choices still can't exceed the band they're in. Full is unbounded.
inline float fixed(float pane, float choice) {
    return std::max(0.0f, std::min(pane, choice));
}

}  // namespace hanabi::reading_column
