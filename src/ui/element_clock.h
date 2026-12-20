#pragma once

// The one slow clock element cards read, and the per-second one their timers
// read. Both run only while a card that needs them is on screen: drawing a
// piece that holds an `ago` token, a live age, a timer or a running step
// registers a holder for the frame, and the frame loop's idle pulse does the
// rest -- a card scrolled away asks for nothing, which is the discipline the
// thinking indicator already follows (kt-s4vb).
//
// `ago` quantises to the half minute so every card on screen agrees about
// what "5 minutes ago" means and a redraw inside one tick changes no words.
// Timers read whole seconds. The capture clock wins when a fixture pins it,
// so a screenshot of a timer is the same screenshot tomorrow.

#include <cstdint>
#include <ctime>

#include "../util/capture_clock.h"

namespace hanabi::element_clock {

struct Holders {
    bool slow = false;  // an ago token or a live age drew this frame
    bool fast = false;  // a timer, a running step or a spinner drew
    std::uint64_t frame = 0;
};

inline Holders& holders() {
    static Holders h;
    return h;
}

// Called by the renderer as it draws; `frame` is the caller's monotonic
// frame count, so last frame's holders never keep this one awake.
inline void hold(std::uint64_t frame, bool fast) {
    Holders& h = holders();
    if (h.frame != frame) h = Holders{false, false, frame};
    if (fast)
        h.fast = true;
    else
        h.slow = true;
}

inline std::int64_t wall_now() { return capture_clock::inbox_now(); }

// The shared half-minute reading.
inline std::int64_t slow_now() {
    const std::int64_t now = wall_now();
    return now - ((now % 30) + 30) % 30;
}

inline std::int64_t fast_now() { return wall_now(); }

}  // namespace hanabi::element_clock
