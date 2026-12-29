#pragma once

// Trackpad scroll events with their phase still on them, for the history
// swipe.
//
// The wheel delta the app polls each frame can't carry a swipe. It's one
// accumulated number with no phase, so nothing can tell where a gesture
// began, whether the fingers have lifted, or whether what just arrived is
// momentum finishing a scroll the reader already ended. A threshold over
// that number would fire on the tail of an ordinary flick, and would fire
// again while the tail lasted.
//
// So this is a local NSEvent monitor in the pinch bridge's shape. It queues
// the precise, phased events whole and hands the event back untouched every
// time: scrolling still reaches whatever is under the fingers, and whether
// a gesture also walks the history is the command system's decision, made
// where it can see what the gesture started over. Momentum and notched
// wheels aren't queued at all. Neither is a gesture carrying a modifier,
// because Shift and Option already mean something to a scroll here.
//
// Deltas arrive in finger points. AppKit folds the natural-scrolling
// switch into its own delta, and `isDirectionInvertedFromDevice` says
// which way it folded, so the bridge undoes that once and nobody above it
// has to care how the reader set the switch. Fingers moving right is
// positive, always.

#include <vector>

namespace hanabi::history_swipe_bridge {

enum class Phase { Began, Changed, Ended, Cancelled };

struct Event {
    double dx = 0.0;  // finger points: right and down are positive
    double dy = 0.0;
    Phase phase = Phase::Changed;
    double x = 0.0;  // content points, top-left origin, as the shell draws
    double y = 0.0;
    double time = 0.0;
};

// Install the local monitor once the window exists. Idempotent, and never
// called from a headless run.
void install();

// What the monitor may queue, restated by the command system every frame.
// The handler decides inside AppKit's dispatch, so it can't wait for a
// frame to ask whether this point is content or the sidebar. A gesture
// that began inside keeps queueing even if the layout moves under it;
// only a beginning is judged against the rect.
void configure(bool armed, double x, double y, double w, double h);

[[nodiscard]] std::vector<Event> take();

// Test only, and only in the scripted build: one precise scroll event
// through AppKit at a content point on the live window, or a whole gesture
// of small ticks at a trackpad's cadence. `delta` is finger points, the
// same spelling the queue uses. Phase 0 began, 1 changed, 2 ended,
// 3 cancelled.
//
// A scroll wheel event is one AppKit will build from a CGEvent, unlike a
// magnification, so there's nothing to measure here: continuous, pixel
// units, and the scroll phase in its documented field. A synthetic event
// reads back with the direction not inverted, so its scrolling delta is
// the negative of the finger points a script asked for.
int post_synthetic(double contentX, double contentY, double delta, int phase);
int post_synthetic_gesture(double contentX, double contentY,
                           double deltaPerTick, int ticks);

}  // namespace hanabi::history_swipe_bridge
