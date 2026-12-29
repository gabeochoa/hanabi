#import <AppKit/AppKit.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "history_swipe_bridge.h"

// Beside the web-view host. A swipe over a page is the page's own history.
extern "C" int hanabi_web_view_at(long window_number, double x, double y);

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
// The pinch bridge measured why a script's event needs this: naming a
// window in a CGEvent leaves the window-relative point unset, so AppKit
// reads the event as the window's corner whatever screen point it carries.
extern "C" void CGEventSetWindowLocation(CGEventRef event, CGPoint point);
#endif

namespace hanabi::history_swipe_bridge {
namespace {

struct State {
    std::mutex mu;
    std::vector<Event> queue;
    bool installed = false;
    bool armed = false;
    bool live = false;  // a gesture that began inside the rect
    bool systemAllows = true;
    double x = 0, y = 0, w = 0, h = 0;
};

State& state() {
    static State value;
    return value;
}

bool logging() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_SWIPE_LOG");
        return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0;
    }();
    return on;
}

NSWindow* the_window() {
    NSWindow* w = [NSApp mainWindow];
    if (!w) w = [NSApp keyWindow];
    if (!w)
        for (NSWindow* c in [NSApp windows])
            if ([c isVisible]) return c;
    return w;
}

NSPoint base_to_content(NSWindow* win, NSPoint base) {
    const NSRect cv = [[win contentView] frame];
    return NSMakePoint(base.x - cv.origin.x,
                       cv.origin.y + cv.size.height - base.y);
}

const char* phase_name(Phase p) {
    switch (p) {
        case Phase::Began: return "began";
        case Phase::Changed: return "changed";
        case Phase::Ended: return "ended";
        case Phase::Cancelled: return "cancelled";
    }
    return "changed";
}

}  // namespace

void install() {
    State& s = state();
    {
        std::lock_guard<std::mutex> g(s.mu);
        if (s.installed) return;
        s.installed = true;
        // "Swipe between pages" is the reader's system choice, and an app
        // that invents its own answer to it is fighting the trackpad.
        // The key is absent until somebody changes the setting, and
        // absent means the system default, which allows the swipe.
        // Read once: flipping it takes effect on the next launch, the
        // same trade the scroll direction already makes.
        id value = [[NSUserDefaults standardUserDefaults]
            objectForKey:@"AppleEnableSwipeNavigateWithScrolls"];
        s.systemAllows = value == nil || [value boolValue];
    }
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskScrollWheel
                                          handler:^NSEvent*(NSEvent* event) {
        // Precise and phased is a trackpad gesture. A notched wheel has
        // no lift to commit on, and momentum is a gesture the reader
        // already finished, so neither is queued -- and the event goes
        // back untouched either way, because scrolling isn't ours to eat.
        if (![event hasPreciseScrollingDeltas] ||
            [event momentumPhase] != NSEventPhaseNone)
            return event;
        const NSEventPhase p = [event phase];
        Phase phase;
        if (p & NSEventPhaseBegan) phase = Phase::Began;
        else if (p & NSEventPhaseCancelled) phase = Phase::Cancelled;
        else if (p & NSEventPhaseEnded) phase = Phase::Ended;
        else if (p & (NSEventPhaseChanged | NSEventPhaseStationary))
            phase = Phase::Changed;
        else
            return event;
        if ([event modifierFlags] &
            (NSEventModifierFlagCommand | NSEventModifierFlagControl |
             NSEventModifierFlagOption | NSEventModifierFlagShift)) {
            std::lock_guard<std::mutex> g(state().mu);
            state().live = false;
            return event;
        }
        NSWindow* win = [event window];
        const bool hadWindow = win != nil;
        if (!win) win = the_window();
        if (!win || (hadWindow && win != the_window())) return event;
        NSPoint base = [event locationInWindow];
        if (!hadWindow) {
            const NSRect frame = [win frame];
            base = NSMakePoint(base.x - frame.origin.x, base.y - frame.origin.y);
        }
        if (phase == Phase::Began &&
            hanabi_web_view_at(static_cast<long>(win.windowNumber), base.x, base.y))
            return event;
        const NSPoint at = base_to_content(win, base);
        // AppKit folded natural scrolling in; unfold it. With the switch
        // on, fingers right already reads positive, and with it off the
        // same hand reads negative.
        const double sign = [event isDirectionInvertedFromDevice] ? 1.0 : -1.0;
        Event out;
        out.dx = sign * [event scrollingDeltaX];
        out.dy = sign * [event scrollingDeltaY];
        out.phase = phase;
        out.x = at.x;
        out.y = at.y;
        out.time = [event timestamp];
        {
            std::lock_guard<std::mutex> g(state().mu);
            State& st = state();
            if (phase == Phase::Began)
                st.live = st.systemAllows && st.armed && at.x >= st.x &&
                          at.y >= st.y && at.x < st.x + st.w &&
                          at.y < st.y + st.h;
            if (!st.live) return event;
            if (st.queue.size() >= 256) st.queue.erase(st.queue.begin());
            st.queue.push_back(out);
            if (phase == Phase::Ended || phase == Phase::Cancelled)
                st.live = false;
        }
        if (logging())
            std::fprintf(stderr,
                         "[swipe] monitor dx=%.2f dy=%.2f phase=%s at=%.1f,%.1f\n",
                         out.dx, out.dy, phase_name(out.phase), out.x, out.y);
        return event;
    }];
}

void configure(bool armed, double x, double y, double w, double h) {
    State& s = state();
    std::lock_guard<std::mutex> g(s.mu);
    s.armed = armed;
    s.x = x;
    s.y = y;
    s.w = w;
    s.h = h;
}

std::vector<Event> take() {
    State& s = state();
    std::lock_guard<std::mutex> g(s.mu);
    std::vector<Event> out = std::move(s.queue);
    s.queue.clear();
    return out;
}

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
namespace {

struct SyntheticTarget {
    long windowNumber = 0;
    NSPoint screen{};
    CGPoint windowLocation{};
    CGFloat screenH = 0;
};

bool synthetic_target(double contentX, double contentY, SyntheticTarget& out) {
    NSWindow* win = the_window();
    if (!win) return false;
    const NSRect cv = [[win contentView] frame];
    const NSRect frame = [win frame];
    out.windowNumber = [win windowNumber];
    out.screen = NSMakePoint(frame.origin.x + cv.origin.x + contentX,
                             frame.origin.y + cv.origin.y + cv.size.height -
                                 contentY);
    out.windowLocation =
        CGPointMake(cv.origin.x + contentX,
                    frame.size.height - cv.origin.y - cv.size.height + contentY);
    out.screenH = [[[NSScreen screens] firstObject] frame].size.height;
    return true;
}

int post_synthetic_event(const SyntheticTarget& target, double delta, int phase,
                         double timestamp) {
    // Pixel units and continuous, which is how a trackpad reports, with
    // the horizontal axis carrying the points. A synthetic event reads
    // back with the direction not inverted (measured with
    // eventWithCGEvent:), so the scrolling delta is the negative of the
    // finger points the script named.
    CGEventRef cg = CGEventCreateScrollWheelEvent2(
        nullptr, kCGScrollEventUnitPixel, 2, 0,
        static_cast<int32_t>(std::lround(-delta)), 0);
    if (cg == nullptr) return 0;
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventIsContinuous, 1);
    const int64_t phases[] = {1, 2, 4, 8};  // began, changed, ended, cancelled
    CGEventSetIntegerValueField(cg, kCGScrollWheelEventScrollPhase,
                                phases[phase < 0 ? 0 : phase > 3 ? 3 : phase]);
    CGEventSetIntegerValueField(cg, static_cast<CGEventField>(51),
                                target.windowNumber);
    CGEventSetLocation(cg, CGPointMake(target.screen.x,
                                       target.screenH - target.screen.y));
    CGEventSetWindowLocation(cg, target.windowLocation);
    CGEventSetTimestamp(
        cg, static_cast<CGEventTimestamp>(timestamp * 1'000'000'000.0));
    NSEvent* event = [NSEvent eventWithCGEvent:cg];
    CFRelease(cg);
    if (event == nil) return 0;
    [NSApp postEvent:event atStart:NO];
    return 1;
}

}  // namespace
#endif

int post_synthetic(double contentX, double contentY, double delta, int phase) {
#ifndef AFTER_HOURS_ENABLE_E2E_TESTING
    (void)contentX; (void)contentY; (void)delta; (void)phase;
    return 0;
#else
    SyntheticTarget target;
    if (!synthetic_target(contentX, contentY, target)) return 0;
    return post_synthetic_event(target, delta, phase,
                                [[NSProcessInfo processInfo] systemUptime]);
#endif
}

int post_synthetic_gesture(double contentX, double contentY,
                           double deltaPerTick, int ticks) {
#ifndef AFTER_HOURS_ENABLE_E2E_TESTING
    (void)contentX; (void)contentY; (void)deltaPerTick; (void)ticks;
    return 0;
#else
    SyntheticTarget target;
    if (ticks <= 0 || !synthetic_target(contentX, contentY, target)) return 0;
    const double uptime = [[NSProcessInfo processInfo] systemUptime];
    const auto started = std::chrono::steady_clock::now();
    std::thread([target, deltaPerTick, ticks, uptime, started] {
        constexpr std::chrono::milliseconds kTick{12};
        for (int i = 0; i <= ticks; ++i) {
            std::this_thread::sleep_until(started + i * kTick);
            @autoreleasepool {
                const bool ended = i == ticks;
                post_synthetic_event(
                    target, ended ? 0.0 : deltaPerTick,
                    i == 0 ? 0 : ended ? 2 : 1,
                    uptime + std::chrono::duration<double>(i * kTick).count());
            }
        }
    }).detach();
    return 1;
#endif
}

}  // namespace hanabi::history_swipe_bridge
