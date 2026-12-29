#pragma once

// How long a panel takes to move, and when it doesn't move at all.
//
// One duration covers the panel motions a reader can feel: the sidebar
// folding to its rail and back, and a pane zoom's portal (its crossfade
// too, where there's no snapshot to travel). Hover plates, spinners and
// the backdrop keep their own clocks -- this is about furniture moving,
// not about everything that changes.
//
// Reduce Motion suppresses the lot. That isn't a shorter duration and it
// isn't a crossfade standing in for travel: the system setting means the
// reader doesn't want the motion, so the effective duration is zero and
// every caller lands on its final layout in the same frame. The stored
// choice survives underneath, so turning Reduce Motion off gives back
// exactly the duration they picked rather than a default.
//
// The default is the fold this app already shipped. A reader who never
// opens the row keeps the motion they know; 0 is there for the reader who
// wants panels to simply be where they asked.

#include <algorithm>

namespace hanabi::panel_animation {

inline constexpr int kMinMs = 0;
inline constexpr int kMaxMs = 400;
inline constexpr int kDefaultMs = 180;
inline constexpr int kStepMs = 20;

inline int clamp_ms(int ms) { return std::clamp(ms, kMinMs, kMaxMs); }

// What a caller should actually spend. Zero means land now.
inline int effective_ms(int stored, bool reduce_motion) {
    return reduce_motion ? 0 : clamp_ms(stored);
}
inline double effective_seconds(int stored, bool reduce_motion) {
    return effective_ms(stored, reduce_motion) / 1000.0;
}

}  // namespace hanabi::panel_animation

namespace hanabi::theme_contrast {

// Percent, with 100 the theme as filed. The arithmetic lives in
// ui/color_math.h; the range lives here so the store can hold a
// hand-edited file to it without pulling the theme in.
inline constexpr int kMin = 50;
inline constexpr int kMax = 200;
inline constexpr int kDefault = 100;
inline constexpr int kStep = 10;
inline int clamp(int percent) { return std::clamp(percent, kMin, kMax); }

}  // namespace hanabi::theme_contrast
