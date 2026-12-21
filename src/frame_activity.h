#pragma once

#include <cstdint>

namespace hanabi {

enum class FrameActivity : std::uint32_t {
    None = 0,
    Startup = 1u << 0,
    PointerInput = 1u << 1,
    KeyInput = 1u << 2,
    WindowResize = 1u << 3,
    WindowExposure = 1u << 4,
    NativeNotification = 1u << 5,
    AsyncReady = 1u << 6,
    SseEvent = 1u << 7,
    StateRequest = 1u << 8,
    SplitChange = 1u << 9,
    Animation = 1u << 10,
    Streaming = 1u << 11,
    Thinking = 1u << 12,
    Scrolling = 1u << 13,
    Dragging = 1u << 14,
    Caret = 1u << 15,
    Timer = 1u << 16,
    PendingFuture = 1u << 17,
    IdlePulse = 1u << 18,
    Backdrop = 1u << 19,
    PendingClick = 1u << 20,
};

constexpr FrameActivity operator|(FrameActivity a, FrameActivity b) {
    return static_cast<FrameActivity>(static_cast<std::uint32_t>(a) |
                                      static_cast<std::uint32_t>(b));
}

constexpr FrameActivity& operator|=(FrameActivity& a, FrameActivity b) {
    a = a | b;
    return a;
}

constexpr bool any(FrameActivity activity) {
    return activity != FrameActivity::None;
}

constexpr bool contains(FrameActivity activity, FrameActivity flag) {
    return (static_cast<std::uint32_t>(activity) &
            static_cast<std::uint32_t>(flag)) != 0;
}

enum class FrameCadence { Idle, Periodic, Backdrop, Pulse, Active };

// Whether a sidebar fold wants frames. A fold that hasn't started counts
// too: the toggle flips the state inside the sidebar's own system, which
// runs after the layout system, so on the next callback the tween is
// still at 1 and only the disagreement between the two flags says a fold
// is due. Without it the fold waited out whatever cadence the app
// happened to be on -- half a second at idle, measured -- and then
// jumped half the tween in one frame, because dt is capped at a tenth of
// a second.
constexpr bool sidebar_fold_due(bool collapsed, bool anim_collapsed,
                                float anim_t) {
    return anim_t < 1.0f || collapsed != anim_collapsed;
}

struct FrameSignals {
    bool pointer_input = false;
    bool key_input = false;
    bool window_resize = false;
    bool window_exposure = false;
    bool native_notification = false;
    bool async_ready = false;
    bool sse_event = false;
    bool state_request = false;
    bool split_change = false;
    bool animation = false;
    bool streaming = false;
    bool thinking = false;  // retained vocabulary; no producer sets it --
                               // thinking never wakes a frame (iss-xxxx)
    bool scrolling = false;
    bool dragging = false;
    bool caret = false;
    bool timer = false;
    bool pending_future = false;
    bool tooltip_dwell = false;
    bool backdrop = false;
    bool pending_click = false;

    void merge_from(const FrameSignals& o) {
        static_assert(sizeof(FrameSignals) == 20,
                      "a new FrameSignals field must be merged here too");
        pointer_input = pointer_input || o.pointer_input;
        key_input = key_input || o.key_input;
        window_resize = window_resize || o.window_resize;
        window_exposure = window_exposure || o.window_exposure;
        native_notification = native_notification || o.native_notification;
        async_ready = async_ready || o.async_ready;
        sse_event = sse_event || o.sse_event;
        state_request = state_request || o.state_request;
        split_change = split_change || o.split_change;
        animation = animation || o.animation;
        streaming = streaming || o.streaming;
        thinking = thinking || o.thinking;
        scrolling = scrolling || o.scrolling;
        dragging = dragging || o.dragging;
        caret = caret || o.caret;
        timer = timer || o.timer;
        pending_future = pending_future || o.pending_future;
        tooltip_dwell = tooltip_dwell || o.tooltip_dwell;
        backdrop = backdrop || o.backdrop;
        pending_click = pending_click || o.pending_click;
    }
};

struct LifecycleFrameState {
    bool fork_request = false;
    bool fork_pending = false;
    bool fork_ready = false;
    bool subagent_request = false;
    bool subagent_pending = false;
    bool subagent_ready = false;
    bool sse_dirty = false;
    bool mute_toggle = false;
    bool toast_active = false;
};

constexpr FrameSignals lifecycle_frame_signals(
    const LifecycleFrameState& state) {
    FrameSignals signals;
    signals.state_request =
        state.fork_request || state.subagent_request || state.mute_toggle;
    signals.pending_future = state.fork_pending || state.subagent_pending;
    signals.async_ready = state.fork_ready || state.subagent_ready;
    signals.sse_event = state.sse_dirty;
    signals.timer = state.sse_dirty || state.toast_active;
    return signals;
}

struct FrameDecision {
    bool render = false;
    FrameCadence cadence = FrameCadence::Idle;
    FrameActivity activity = FrameActivity::None;
};

class FrameActivityTransitions {
  public:
    FrameSignals observe(bool search_open, std::uint64_t cache_epoch,
                         std::uint64_t shortcut_revision = 0,
                         std::uint64_t font_revision = 0) {
        FrameSignals signals;
        signals.animation = search_open;
        if (initialized_) {
            signals.state_request = (search_open_ && !search_open) ||
                                    cache_epoch_ != cache_epoch ||
                                    shortcut_revision_ != shortcut_revision ||
                                    font_revision_ != font_revision;
        }
        initialized_ = true;
        search_open_ = search_open;
        cache_epoch_ = cache_epoch;
        shortcut_revision_ = shortcut_revision;
        font_revision_ = font_revision;
        return signals;
    }

  private:
    bool initialized_ = false;
    bool search_open_ = false;
    std::uint64_t cache_epoch_ = 0;
    std::uint64_t shortcut_revision_ = 0;
    std::uint64_t font_revision_ = 0;
};

class FrameActivityPolicy {
  public:
    // Not 16666: that's exactly two 120 Hz display periods, so ordinary
    // callback jitter pushed about half the frames to the third callback
    // and the active cadence measured 46 presented fps with a 25 ms
    // median gap rather than 60 at 17. A couple of milliseconds of
    // headroom can't admit the first callback (8.3 ms) and reliably
    // admits the second, which is the whole job. Pulse already worked
    // this way, at 33 ms rather than 33.3.
    static constexpr std::uint64_t kActiveIntervalUs = 14500;
    static constexpr std::uint64_t kPulseIntervalUs = 33000;  // four 120 Hz callbacks, two 60 Hz ones
    // 15 fps for a backdrop on its own, with the same headroom trick as
    // Active: not 66666, because that's exactly eight 120 Hz callbacks
    // (four at 60 Hz) and jitter would push half the frames one callback
    // later, and an uneven 67/75 ms alternation is exactly the judder
    // a slow cadence can't afford. 63.5 ms can't admit the seventh
    // callback (58.3 ms) and reliably admits the eighth, so the pacing
    // is even on both displays.
    //
    // 15 is the scenes' own arithmetic, not a taste. Nothing in any
    // scene moves fast: the flock's birds are the fastest sharp thing
    // at 24-42 points a second on a 3-point texel, orbit's satellites
    // do about 32, embers 25, and the smoke's glow centres peak at
    // about 33 on a 6-point texel with 180 points of falloff around
    // them; everything else is under 17, most of it under 10
    // (docs/perf/BACKDROP.md has the table). At 15 fields a second no
    // body moves more than one of its own texels a field -- bilinear
    // filtering has already blurred anything smaller -- and the one
    // periodic motion, a bird's 1.1 Hz wing flap, gets thirteen
    // samples a period. 60 bought four times the CPU for steps of a
    // quarter of a texel, which the texture can't show.
    static constexpr std::uint64_t kBackdropIntervalUs = 63500;
    static constexpr std::uint64_t kPeriodicIntervalUs = 100000;
    static constexpr std::uint64_t kIdleIntervalUs = 500000;

    explicit FrameActivityPolicy(bool enabled = true) : enabled_(enabled) {}

    FrameDecision decide(std::uint64_t now_us, const FrameSignals& s) {
        FrameDecision out;
        add_signals(out, s);
        out.cadence = cadence_for(s);

        if (!enabled_) {
            out.render = true;
            return out;
        }
        if (!started_) {
            out.render = true;
            out.activity |= FrameActivity::Startup;
            return out;
        }
        if (has_immediate_wake(s)) {
            out.render = true;
            return out;
        }

        const std::uint64_t interval = interval_for(out.cadence);
        out.render = now_us - last_frame_us_ >= interval;
        if (out.render && out.cadence == FrameCadence::Idle)
            out.activity |= FrameActivity::IdlePulse;
        return out;
    }

    void rendered(std::uint64_t now_us) {
        started_ = true;
        last_frame_us_ = now_us;
    }

    bool started() const { return started_; }
    std::uint64_t last_frame_us() const { return last_frame_us_; }

  private:
    static bool has_immediate_wake(const FrameSignals& s) {
        // A pending click is input that already arrived: HandleClicks
        // runs after layout and sets HasClickListener.down, which the
        // systems that build the UI only read on the next rendered
        // frame (frame_activity_collect.h). Making it wait for a
        // cadence is making the reader's own tap wait, which is the
        // one thing immediate wakes exist to prevent.
        return s.pointer_input || s.key_input || s.window_resize ||
               s.window_exposure || s.native_notification || s.async_ready ||
               s.sse_event || s.state_request || s.split_change ||
               s.pending_click;
    }

    static FrameCadence cadence_for(const FrameSignals& s) {
        if (s.animation || s.streaming || s.scrolling || s.dragging)
            return FrameCadence::Active;
        if (s.tooltip_dwell) return FrameCadence::Active;
        // An animated backdrop gets a cadence of its own, between the
        // two it used to get. With no signal it rode the 2 fps idle
        // pulse and a half-second texture step -- the owner's 0.5 fps
        // slideshow. At Active it kept the whole immediate-mode UI
        // rebuilding sixty times a second plus a fresh CPU field a
        // frame, which measured about a full core for a frontmost
        // window nobody was touching. A frame faster than the field
        // can change is a rebuild of the same picture, so the backdrop
        // alone asks for kBackdropIntervalUs; anything real on screen
        // still gets Active above it, and a caret or timer beside it
        // gets this rather than the slower Periodic.
        if (s.backdrop) return FrameCadence::Backdrop;
        // THINKING sets no cadence (iss-xxxx): the indicator is wall-clock
        // and renders on frames drawn for another reason. Text arriving is
        // `streaming`, and stays at the display rate.
        if (s.caret || s.timer || s.pending_future)
            return FrameCadence::Periodic;
        return FrameCadence::Idle;
    }

    static std::uint64_t interval_for(FrameCadence cadence) {
        if (cadence == FrameCadence::Active) return kActiveIntervalUs;
        if (cadence == FrameCadence::Pulse) return kPulseIntervalUs;
        if (cadence == FrameCadence::Backdrop) return kBackdropIntervalUs;
        if (cadence == FrameCadence::Periodic) return kPeriodicIntervalUs;
        return kIdleIntervalUs;
    }

    static void add_signals(FrameDecision& out, const FrameSignals& s) {
        if (s.pointer_input) out.activity |= FrameActivity::PointerInput;
        if (s.key_input) out.activity |= FrameActivity::KeyInput;
        if (s.window_resize) out.activity |= FrameActivity::WindowResize;
        if (s.window_exposure) out.activity |= FrameActivity::WindowExposure;
        if (s.native_notification)
            out.activity |= FrameActivity::NativeNotification;
        if (s.async_ready) out.activity |= FrameActivity::AsyncReady;
        if (s.sse_event) out.activity |= FrameActivity::SseEvent;
        if (s.state_request) out.activity |= FrameActivity::StateRequest;
        if (s.split_change) out.activity |= FrameActivity::SplitChange;
        if (s.animation) out.activity |= FrameActivity::Animation;
        if (s.streaming) out.activity |= FrameActivity::Streaming;
        if (s.thinking) out.activity |= FrameActivity::Thinking;
        if (s.scrolling) out.activity |= FrameActivity::Scrolling;
        if (s.dragging) out.activity |= FrameActivity::Dragging;
        if (s.caret) out.activity |= FrameActivity::Caret;
        if (s.timer) out.activity |= FrameActivity::Timer;
        if (s.pending_future) out.activity |= FrameActivity::PendingFuture;
        if (s.backdrop) out.activity |= FrameActivity::Backdrop;
        if (s.pending_click) out.activity |= FrameActivity::PendingClick;
    }

    bool enabled_ = true;
    bool started_ = false;
    std::uint64_t last_frame_us_ = 0;
};

// Whether a backdrop field is worth evaluating again yet, asked by the
// shell on every frame it happens to draw. The cadence above only bounds
// frames the backdrop asks for itself: scrolling, streaming or a fold
// hold Active for their own reasons, and a shell that requests a field
// whenever the clock moved would hand the worker pool its sixty fields
// a second back for exactly as long as the reader is doing something.
// The UI stays at the display's rate and the field stays at its own.
//
// 60 ms rather than the policy's 63.5, because the shell reads the clock
// inside the frame rather than at the callback: at a steady 15 fps the
// gap between draws is 66.7 ms plus wherever in the frame the backdrop
// fell, and a threshold too close to it would skip a field now and then
// and show the same picture twice. It's still far enough above 50 ms
// that an Active loop lands a field every fourth frame and never every
// third, and sporadic immediate wakes can't ask for more than about
// sixteen fields a second per palette however they arrive.
inline constexpr double kBackdropFieldIntervalSeconds = 0.060;
constexpr bool backdrop_field_due(double now_seconds,
                                  double requested_seconds) {
    return now_seconds - requested_seconds >= kBackdropFieldIntervalSeconds;
}

}
