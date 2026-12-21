#pragma once

// Trackpad magnification, with the anchor and the phase still on it.
//
// The library does have a pinch monitor, and it isn't enough to zoom a pane
// with: it keeps an accumulated delta and a bool, throws away where the
// fingers were and which phase the gesture is in, doesn't say which window
// it belongs to, and nothing installs it (afterhours_gaps.md #657). A
// threshold with a latch needs the gesture's own events, and zooming the
// pane under the fingers needs the point the gesture started at rather than
// wherever the pointer has drifted to by the time a frame runs.
//
// So this is the app's own local NSEvent monitor, in the shape the gap asks
// the library for. Events queue whole -- delta, phase, content-space point,
// event timestamp, Option -- and the frame drains them in order. Nothing
// here is consumed on read by a second reader, because there's only one
// queue and only the zoom system takes from it.

#include <vector>

namespace hanabi::pinch_bridge {

enum class Phase { Began, Changed, Ended, Cancelled, None };

struct Event {
    double delta = 0.0;  // NSEvent.magnification, per event: +0.01 grows 1%
    Phase phase = Phase::None;
    double x = 0.0;  // content points, top-left origin, as the shell draws
    double y = 0.0;
    double time = 0.0;  // the event's own timestamp, not when a frame read it
    bool option = false;
    bool hadWindow = true;
};

// Install the local monitor once the window exists. Idempotent, and never
// called from a headless run.
void install();

// What the monitor may take, restated by the zoom system every frame. The
// handler has to decide inside AppKit's dispatch whether this pinch is the
// layout's or somebody else's, so it can't wait for a frame to ask: with
// the switch off, over the picture viewer, or outside the workspace, the
// event goes back untouched.
void configure(bool armed, bool contentClaimed, double x, double y, double w,
               double h);

[[nodiscard]] bool pending();
[[nodiscard]] std::vector<Event> take();

// Test only, and only in the scripted build: magnification through
// AppKit, at a content point on the live window. AppKit won't construct a
// magnify event through any public NSEvent factory --
// otherEventWithType: raises -- so this builds the CGEvent the window
// server would have built (a gesture event carrying the magnification
// subtype, amount, phase and window in their CG fields, measured by
// scanning what eventWithCGEvent: reads back) and puts it on NSApp's own
// queue. Naming the window matters: an event posted to the process
// arrives windowless and takes the monitor's screen-point fallback, which
// isn't the branch a trackpad's event ever takes.
//
// One event, phase 0 began, 1 changed, 2 ended, 3 cancelled.
int post_synthetic(double contentX, double contentY, double delta, int phase,
                   bool option);

// A whole gesture the way fingers make one: the first tick began, the rest
// changed, then ended carrying nothing, each tick small and 12ms after the
// one before it. It runs on its own thread, because a script command per
// tick spaces events by the harness's frame cadence instead of a
// trackpad's, and a burst through the window server doesn't survive
// either -- the server coalesces it into one large delta, measured at
// twenty ticks of 0.012 arriving as a single 0.240. The timestamps say
// when each tick was due, so a frame that drains several at once still
// reads the gesture the fingers made.
int post_synthetic_gesture(double contentX, double contentY,
                           double deltaPerTick, int ticks);

}  // namespace hanabi::pinch_bridge
