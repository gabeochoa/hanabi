#import <AppKit/AppKit.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "pinch_bridge.h"

// Beside the web-view host. A pinch over a page zooms the page.
extern "C" int hanabi_web_view_at(long window_number, double x, double y);

#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
// Not in a header, and a script's magnification needs it: naming a window
// in a CGEvent leaves the window-relative point unset, so AppKit reads the
// event as the window's top-left corner whatever screen point it carries.
// Measured with eventWithCGEvent: on a real window.
extern "C" void CGEventSetWindowLocation(CGEventRef event, CGPoint point);
#endif

namespace hanabi::pinch_bridge {
namespace {

struct State {
    std::mutex mu;
    std::vector<Event> queue;
    bool installed = false;
    bool armed = false;
    bool contentClaimed = false;
    double x = 0, y = 0, w = 0, h = 0;
};

State& state() {
    static State value;
    return value;
}

bool logging() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_PINCH_LOG");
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

// Window base coordinates (bottom-left, the frame's own origin) into the
// content points the shell draws in. The same conversion resize_drive.mm
// runs the other way for its native input, so a point a script names and a
// point this monitor reports are one space.
NSPoint base_to_content(NSWindow* win, NSPoint base) {
    const NSRect cv = [[win contentView] frame];
    return NSMakePoint(base.x - cv.origin.x,
                       cv.origin.y + cv.size.height - base.y);
}

Phase phase_of(NSEvent* event) {
    const NSEventPhase p = [event phase];
    if (p & NSEventPhaseEnded) return Phase::Ended;
    if (p & NSEventPhaseCancelled) return Phase::Cancelled;
    if (p & NSEventPhaseBegan) return Phase::Began;
    if (p & (NSEventPhaseChanged | NSEventPhaseStationary)) return Phase::Changed;
    return Phase::None;
}

const char* phase_name(Phase p) {
    switch (p) {
        case Phase::Began: return "began";
        case Phase::Changed: return "changed";
        case Phase::Ended: return "ended";
        case Phase::Cancelled: return "cancelled";
        case Phase::None: return "none";
    }
    return "none";
}

}  // namespace

void install() {
    State& s = state();
    {
        std::lock_guard<std::mutex> g(s.mu);
        if (s.installed) return;
        s.installed = true;
    }
    // A local monitor, not a gesture recognizer on a view, for the
    // reference's reason: whether this pinch belongs to the layout is an
    // event question -- the switch, the workspace, the picture viewer --
    // and scroll is never touched. Returning nil consumes it, so a pinch
    // that zoomed a pane doesn't also reach whatever is underneath.
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskMagnify
                                          handler:^NSEvent*(NSEvent* event) {
        NSWindow* win = [event window];
        const bool hadWindow = win != nil;
        if (!win) win = the_window();
        if (!win) return event;
        // A pinch headed for another window of this app isn't the live
        // window's, whatever it contains.
        if (hadWindow && win != the_window()) return event;
        // A windowless event carries a screen point rather than a point in
        // a window. A local monitor only sees events headed for this app,
        // so it's still ours; the frame turns it back into window base
        // coordinates. A trackpad's event names its window and doesn't
        // come through here, which is why the windowed script names the
        // live window too instead of proving this fallback.
        NSPoint base = [event locationInWindow];
        if (!hadWindow) {
            const NSRect frame = [win frame];
            base = NSMakePoint(base.x - frame.origin.x, base.y - frame.origin.y);
        }
        if (hanabi_web_view_at(static_cast<long>(win.windowNumber), base.x, base.y))
            return event;
        const NSPoint at = base_to_content(win, base);
        Event out;
        out.delta = [event magnification];
        out.phase = phase_of(event);
        out.x = at.x;
        out.y = at.y;
        out.time = [event timestamp];
        out.option = ([event modifierFlags] & NSEventModifierFlagOption) != 0;
        out.hadWindow = hadWindow;
        {
            std::lock_guard<std::mutex> g(state().mu);
            State& st = state();
            if (!st.armed || st.contentClaimed || at.x < st.x || at.y < st.y ||
                at.x >= st.x + st.w || at.y >= st.y + st.h) {
                if (logging())
                    std::fprintf(stderr,
                                 "[pinch] passed mag=%.4f phase=%s at=%.1f,%.1f "
                                 "armed=%d claimed=%d\n",
                                 out.delta, phase_name(out.phase), out.x, out.y,
                                 (int)st.armed, (int)st.contentClaimed);
                return event;
            }
            // A gesture is tens of events. Hundreds queued means no frame
            // has drained them, and the oldest are a gesture nobody is
            // still making.
            if (st.queue.size() >= 256) st.queue.erase(st.queue.begin());
            st.queue.push_back(out);
        }
        if (logging())
            std::fprintf(stderr,
                         "[pinch] monitor mag=%.4f phase=%s at=%.1f,%.1f "
                         "time=%.3f option=%d window=%d\n",
                         out.delta, phase_name(out.phase), out.x, out.y, out.time,
                         (int)out.option, (int)out.hadWindow);
        return nil;
    }];
}

void configure(bool armed, bool contentClaimed, double x, double y, double w,
               double h) {
    State& s = state();
    std::lock_guard<std::mutex> g(s.mu);
    s.armed = armed;
    s.contentClaimed = contentClaimed;
    s.x = x;
    s.y = y;
    s.w = w;
    s.h = h;
}

bool pending() {
    State& s = state();
    std::lock_guard<std::mutex> g(s.mu);
    return !s.queue.empty();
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

// Where one synthetic pinch lands, read off the live window once. A gesture
// outlives the frame that started it, so it keeps these values rather than
// reaching for a window from its own thread.
struct SyntheticTarget {
    long windowNumber = 0;
    NSPoint screen{};
    CGPoint windowLocation{};
    CGFloat screenH = 0;
};

bool synthetic_target(double contentX, double contentY,
                      SyntheticTarget& out) {
    NSWindow* win = the_window();
    if (!win) return false;
    const NSRect cv = [[win contentView] frame];
    const NSRect frame = [win frame];
    out.windowNumber = [win windowNumber];
    out.screen = NSMakePoint(frame.origin.x + cv.origin.x + contentX,
                             frame.origin.y + cv.origin.y + cv.size.height -
                                 contentY);
    // Window location runs from the frame's top-left, title bar included,
    // where the screen point above and locationInWindow both run from the
    // bottom. The monitor's log is the check: a script naming 700,300 has
    // to be read back at 700,300.
    out.windowLocation =
        CGPointMake(cv.origin.x + contentX,
                    frame.size.height - cv.origin.y - cv.size.height +
                        contentY);
    out.screenH = [[[NSScreen screens] firstObject] frame].size.height;
    return true;
}

int post_synthetic_event(const SyntheticTarget& target, double delta,
                         int phase, bool option, double timestamp) {
    CGEventRef cg = CGEventCreate(nullptr);
    if (cg == nullptr) return 0;
    // 29 is a gesture, 51 names its window, field 110 names which gesture
    // (8, magnification), 113 carries the amount and 132 the phase. None
    // of these is in a header; they were measured by setting fields and
    // reading back what eventWithCGEvent: made of them, and the monitor's
    // log in the windowed run is the check that they still mean that.
    // Timestamps are nanoseconds of system uptime, which is what
    // [NSEvent timestamp] hands the tracker back in seconds.
    CGEventSetType(cg, static_cast<CGEventType>(29));
    CGEventSetIntegerValueField(cg, static_cast<CGEventField>(51),
                                target.windowNumber);
    CGEventSetIntegerValueField(cg, static_cast<CGEventField>(110), 8);
    CGEventSetDoubleValueField(cg, static_cast<CGEventField>(113), delta);
    const int64_t phases[] = {1, 2, 4, 8};  // began, changed, ended, cancelled
    CGEventSetIntegerValueField(cg, static_cast<CGEventField>(132),
                                phases[phase < 0 ? 0 : phase > 3 ? 3 : phase]);
    CGEventSetLocation(cg, CGPointMake(target.screen.x,
                                       target.screenH - target.screen.y));
    CGEventSetWindowLocation(cg, target.windowLocation);
    CGEventSetTimestamp(
        cg, static_cast<CGEventTimestamp>(timestamp * 1'000'000'000.0));
    if (option) CGEventSetFlags(cg, kCGEventFlagMaskAlternate);
    NSEvent* event = [NSEvent eventWithCGEvent:cg];
    CFRelease(cg);  // the NSEvent retained it, if it made one at all
    if (event == nil) return 0;
    [NSApp postEvent:event atStart:NO];
    return 1;
}

}  // namespace
#endif

int post_synthetic(double contentX, double contentY, double delta, int phase,
                   bool option) {
#ifndef AFTER_HOURS_ENABLE_E2E_TESTING
    (void)contentX; (void)contentY; (void)delta; (void)phase; (void)option;
    return 0;
#else
    SyntheticTarget target;
    if (!synthetic_target(contentX, contentY, target)) return 0;
    return post_synthetic_event(
        target, delta, phase, option,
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
    // -[NSApplication postEvent:atStart:] is documented callable from any
    // thread, which is what lets a gesture keep a trackpad's cadence while
    // the frame loop carries on draining it.
    std::thread([target, deltaPerTick, ticks, uptime, started] {
        // Twelve milliseconds a tick: a trackpad reports faster than the
        // display draws, so some frames drain one tick and some drain two.
        constexpr std::chrono::milliseconds kTick{12};
        for (int i = 0; i <= ticks; ++i) {
            std::this_thread::sleep_until(started + i * kTick);
            @autoreleasepool {
                const bool ended = i == ticks;
                post_synthetic_event(
                    target, ended ? 0.0 : deltaPerTick,
                    i == 0 ? 0 : ended ? 2 : 1, false,
                    uptime + std::chrono::duration<double>(i * kTick).count());
            }
        }
    }).detach();
    return 1;
#endif
}

}  // namespace hanabi::pinch_bridge
