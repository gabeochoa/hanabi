#include <cstdint>
#include <initializer_list>
#include <cstddef>
#include <cstdio>

#include "../../src/frame_activity.h"
#include "../../src/ui/element_clock.h"

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                                \
        }                                                              \
    } while (0)

using hanabi::FrameActivity;
using hanabi::FrameActivityPolicy;
using hanabi::FrameCadence;
using hanabi::FrameSignals;

static int run_for_one_second(FrameSignals signals) {
    FrameActivityPolicy policy;
    int frames = 0;
    for (std::uint64_t now = 0; now < 1000000; now += 8333) {
        auto d = policy.decide(now, signals);
        if (!d.render) continue;
        ++frames;
        policy.rendered(now);
    }
    return frames;
}

static void startup_draws_immediately() {
    FrameActivityPolicy policy;
    auto d = policy.decide(0, {});
    CHECK(d.render);
    CHECK(hanabi::contains(d.activity, FrameActivity::Startup));
}

static void fully_idle_draws_two_safety_frames_per_second() {
    const int frames = run_for_one_second({});
    CHECK(frames >= 2);
    CHECK(frames <= 3);
}

static void pointer_input_wakes_on_the_next_callback() {
    FrameActivityPolicy policy;
    CHECK(policy.decide(0, {}).render);
    policy.rendered(0);
    CHECK(!policy.decide(8333, {}).render);
    FrameSignals s;
    s.pointer_input = true;
    auto d = policy.decide(16666, s);
    CHECK(d.render);
    CHECK(d.cadence == FrameCadence::Idle);
}

static void key_input_wakes_on_the_next_callback() {
    FrameActivityPolicy policy;
    policy.rendered(0);
    FrameSignals s;
    s.key_input = true;
    CHECK(policy.decide(8333, s).render);
}

static void active_work_stays_at_sixty_frames_per_second() {
    for (int kind = 0; kind < 4; ++kind) {
        FrameSignals s;
        if (kind == 0) s.animation = true;
        if (kind == 1) s.streaming = true;
        if (kind == 2) s.scrolling = true;
        if (kind == 3) s.dragging = true;
        const int frames = run_for_one_second(s);
        CHECK(frames >= 59);
        CHECK(frames <= 61);
    }
}

// A thinking turn wakes NO frames of its own (iss-s4vb): the indicator is
// wall-clock and renders on frames drawn for another reason. Thinking WITH
// text arriving is streaming, at the display rate.
static void thinking_does_not_wake_frames() {
    FrameSignals s;
    s.thinking = true;
    const int frames = run_for_one_second(s);
    CHECK(frames >= 2);
    CHECK(frames <= 3);
    s.streaming = true;
    CHECK(run_for_one_second(s) >= 59);
}

static void periodic_work_stays_at_ten_frames_per_second() {
    for (int kind = 0; kind < 3; ++kind) {
        FrameSignals s;
        if (kind == 0) s.caret = true;
        if (kind == 1) s.timer = true;
        if (kind == 2) s.pending_future = true;
        const int frames = run_for_one_second(s);
        CHECK(frames >= 10);
        CHECK(frames <= 11);
    }
}

static void external_transitions_wake_immediately() {
    for (int kind = 0; kind < 7; ++kind) {
        FrameActivityPolicy policy;
        policy.rendered(0);
        FrameSignals s;
        if (kind == 0) s.window_resize = true;
        if (kind == 1) s.window_exposure = true;
        if (kind == 2) s.native_notification = true;
        if (kind == 3) s.async_ready = true;
        if (kind == 4) s.sse_event = true;
        if (kind == 5) s.state_request = true;
        if (kind == 6) s.split_change = true;
        CHECK(policy.decide(8333, s).render);
    }
}

static void fixed_ten_fps_prototype_adds_visible_input_latency() {
    FrameActivityPolicy policy;
    policy.rendered(0);
    FrameSignals fixed;
    fixed.timer = true;
    std::uint64_t firstFrame = 0;
    for (std::uint64_t now = 8333; now <= 110000; now += 8333) {
        if (!policy.decide(now, fixed).render) continue;
        firstFrame = now;
        break;
    }
    CHECK(firstFrame >= 100000);

    FrameActivityPolicy eventDriven;
    eventDriven.rendered(0);
    FrameSignals input;
    input.key_input = true;
    CHECK(eventDriven.decide(8333, input).render);
}

static void caret_scroll_and_stream_keep_their_cadence() {
    FrameSignals caret;
    caret.caret = true;
    CHECK(run_for_one_second(caret) >= 10);

    for (int kind = 1; kind < 3; ++kind) {
        FrameSignals active;
        if (kind == 1) active.scrolling = true;
        if (kind == 2) active.streaming = true;
        const int frames = run_for_one_second(active);
        CHECK(frames >= 59);
        CHECK(frames <= 61);
    }
    FrameSignals thinking;
    thinking.thinking = true;
    const int idleFrames = run_for_one_second(thinking);
    CHECK(idleFrames >= 2);
    CHECK(idleFrames <= 3);
}

static void split_and_native_notification_wake_in_one_callback() {
    FrameActivityPolicy splitPolicy;
    splitPolicy.rendered(0);
    FrameSignals split;
    split.split_change = true;
    CHECK(splitPolicy.decide(8333, split).render);

    FrameActivityPolicy notificationPolicy;
    notificationPolicy.rendered(0);
    FrameSignals notification;
    notification.native_notification = true;
    CHECK(notificationPolicy.decide(8333, notification).render);
}

static void lazy_cache_and_search_transitions_wake() {
    hanabi::FrameActivityTransitions transitions;
    auto initial = transitions.observe(false, 7);
    CHECK(!initial.state_request);
    CHECK(!initial.animation);

    auto searchOpen = transitions.observe(true, 7);
    CHECK(searchOpen.animation);
    auto searchStillOpen = transitions.observe(true, 7);
    CHECK(searchStillOpen.animation);
    CHECK(!searchStillOpen.state_request);

    auto searchReleased = transitions.observe(false, 7);
    CHECK(searchReleased.state_request);
    CHECK(!searchReleased.animation);
    CHECK(!transitions.observe(false, 7).state_request);

    auto cacheWiped = transitions.observe(false, 8, 0);
    CHECK(cacheWiped.state_request);
    CHECK(!transitions.observe(false, 8, 0).state_request);

    auto shortcutChanged = transitions.observe(false, 8, 1, 0);
    CHECK(shortcutChanged.state_request);
    CHECK(!transitions.observe(false, 8, 1, 0).state_request);

    auto fontChanged = transitions.observe(false, 8, 1, 1);
    CHECK(fontChanged.state_request);
    FrameActivityPolicy fontPolicy;
    fontPolicy.rendered(0);
    CHECK(fontPolicy.decide(8333, fontChanged).render);
    CHECK(!transitions.observe(false, 8, 1, 1).state_request);
}

static void lifecycle_transitions_wake_without_idle_delay() {
    for (int kind = 0; kind < 8; ++kind) {
        hanabi::LifecycleFrameState state;
        if (kind == 0) state.fork_request = true;
        if (kind == 1) state.fork_pending = true;
        if (kind == 2) state.fork_ready = true;
        if (kind == 3) state.subagent_request = true;
        if (kind == 4) state.subagent_pending = true;
        if (kind == 5) state.subagent_ready = true;
        if (kind == 6) state.sse_dirty = true;
        if (kind == 7) state.mute_toggle = true;
        const FrameSignals signals = hanabi::lifecycle_frame_signals(state);
        FrameActivityPolicy policy;
        policy.rendered(0);
        if (state.fork_pending || state.subagent_pending) {
            CHECK(signals.pending_future);
            CHECK(policy.decide(8333, signals).cadence ==
                  FrameCadence::Periodic);
        } else {
            CHECK(policy.decide(8333, signals).render);
        }
    }

    const FrameSignals toast =
        hanabi::lifecycle_frame_signals({.toast_active = true});
    CHECK(toast.timer);
    FrameActivityPolicy actionPolicy;
    actionPolicy.rendered(0);
    FrameSignals pointer;
    pointer.pointer_input = true;
    CHECK(actionPolicy.decide(8333, pointer).render);
}

static void legacy_mode_rebuilds_every_callback() {
    FrameActivityPolicy policy(false);
    int frames = 0;
    for (std::uint64_t now = 0; now < 1000000; now += 8333) {
        if (policy.decide(now, {}).render) {
            ++frames;
            policy.rendered(now);
        }
    }
    CHECK(frames >= 120);
}

static void a_tooltip_dwell_gets_frames_to_finish_counting() {
    FrameSignals idle;
    FrameActivityPolicy idlePolicy;
    float idleHeld = 0.0f;
    std::uint64_t idleLast = 0;
    bool idleRevealed = false;
    std::uint64_t idleRevealUs = 0;
    for (std::uint64_t now = 0; now < 5000000 && !idleRevealed; now += 8333) {
        auto d = idlePolicy.decide(now, idle);
        if (!d.render) continue;
        const float dt =
            idleLast == 0 ? 0.0f
                          : static_cast<float>(now - idleLast) / 1000000.0f;
        idleLast = now;
        idleHeld += dt > 0.1f ? 0.1f : dt;
        idlePolicy.rendered(now);
        if (idleHeld >= 0.5f) {
            idleRevealed = true;
            idleRevealUs = now;
        }
    }
    CHECK(idleRevealed);
    CHECK(idleRevealUs > 1500000);

    FrameSignals dwell;
    dwell.tooltip_dwell = true;
    FrameActivityPolicy dwellPolicy;
    float held = 0.0f;
    std::uint64_t last = 0;
    bool revealed = false;
    std::uint64_t revealUs = 0;
    for (std::uint64_t now = 0; now < 5000000 && !revealed; now += 8333) {
        auto d = dwellPolicy.decide(now, dwell);
        if (!d.render) continue;
        const float dt =
            last == 0 ? 0.0f : static_cast<float>(now - last) / 1000000.0f;
        last = now;
        held += dt > 0.1f ? 0.1f : dt;
        dwellPolicy.rendered(now);
        if (held >= 0.5f) {
            revealed = true;
            revealUs = now;
        }
    }
    CHECK(revealed);
    CHECK(revealUs >= 500000);
    CHECK(revealUs <= 560000);

    FrameSignals settled;
    CHECK(run_for_one_second(settled) <= 4);
}

static void the_windowed_merge_carries_every_signal() {
    FrameSignals collected;
    collected.tooltip_dwell = true;

    FrameSignals frame;
    frame.merge_from(collected);
    CHECK(frame.tooltip_dwell);

    // What app_frame() actually does: a fresh frame's own input signals, then
    // the app's collected ones merged in. Every field the collector can set
    // must survive that, which is what the field-by-field copy failed at.
    const auto every_field = [](bool value) {
        FrameSignals s;
        s.pointer_input = value; s.key_input = value; s.window_resize = value;
        s.window_exposure = value; s.native_notification = value;
        s.async_ready = value; s.sse_event = value; s.state_request = value;
        s.split_change = value; s.animation = value; s.streaming = value;
        s.thinking = value; s.scrolling = value; s.dragging = value;
        s.caret = value; s.timer = value; s.pending_future = value;
        s.tooltip_dwell = value; s.backdrop = value; s.pending_click = value;
        return s;
    };
    FrameSignals empty;
    FrameSignals merged;
    merged.merge_from(every_field(true));
    const auto* on = reinterpret_cast<const unsigned char*>(&merged);
    const auto* off = reinterpret_cast<const unsigned char*>(&empty);
    for (std::size_t i = 0; i < sizeof(FrameSignals); ++i) {
        CHECK(on[i] != 0);
        CHECK(off[i] == 0);
    }

    FrameSignals pointerOnly;
    pointerOnly.pointer_input = true;
    pointerOnly.merge_from(FrameSignals{});
    CHECK(pointerOnly.pointer_input);
}

static void a_hovered_tooltip_reveals_on_the_windowed_cadence() {
    // The windowed loop's own arithmetic: a real steady clock, a callback that
    // only runs when the policy says render, and main.cpp's 0.1s dt clamp.
    const auto reveal_ms = [](bool dwell_reaches_the_frame_loop) {
        FrameActivityPolicy policy;
        float held = 0.0f;
        std::uint64_t last = 0;
        for (std::uint64_t now = 0; now < 5000000; now += 8333) {
            FrameSignals frame;
            FrameSignals collected;
            collected.tooltip_dwell = held < 0.5f;
            if (dwell_reaches_the_frame_loop) {
                frame.merge_from(collected);
            } else {
                frame.caret = collected.caret;
                frame.timer = collected.timer;
                frame.pending_future = collected.pending_future;
            }
            const auto d = policy.decide(now, frame);
            if (!d.render) continue;
            const float dt =
                last == 0 ? 0.0f
                          : static_cast<float>(now - last) / 1000000.0f;
            last = now;
            held += dt > 0.1f ? 0.1f : dt;
            policy.rendered(now);
            if (held >= 0.5f) return static_cast<int>(now / 1000);
        }
        return -1;
    };

    const int wired = reveal_ms(true);
    CHECK(wired >= 500);
    CHECK(wired <= 560);

    const int dropped = reveal_ms(false);
    CHECK(dropped > 1500);
}

// Ten seconds of display callbacks at one rate, in counts: how many
// frames the policy admitted, the widest gap between two of them, and
// how many backdrop fields the shell would have asked the workers for
// on those frames (hanabi::backdrop_field_due, the way field_entry
// asks it -- a request stamps the clock, a frame that isn't due draws
// the texture it has).
struct CadenceRun { int frames; std::uint64_t worst_gap_us; int fields; };
static CadenceRun run_callbacks(FrameSignals signals, std::uint64_t callback_us,
                                std::uint64_t jitter_us = 0) {
    FrameActivityPolicy policy;
    CadenceRun out{0, 0, 0};
    std::uint64_t last = 0;
    double requested = -1.0;
    for (std::uint64_t i = 0; i * callback_us < 10000000; ++i) {
        const std::uint64_t now =
            i * callback_us + (i * 7 % 3) * (jitter_us / 2);
        if (!policy.decide(now, signals).render) continue;
        if (out.frames > 0 && now - last > out.worst_gap_us)
            out.worst_gap_us = now - last;
        last = now;
        ++out.frames;
        policy.rendered(now);
        const double seconds = static_cast<double>(now) / 1000000.0;
        if (hanabi::backdrop_field_due(seconds, requested)) {
            requested = seconds;
            ++out.fields;
        }
    }
    return out;
}

static void an_animated_backdrop_gets_its_own_cadence() {
    // Both ends of this were shipped and both were wrong. With no
    // signal the backdrop rode the idle pulse -- 1.90 presented fps
    // measured in the windowed loop at 1709x1050, every frame a fast
    // one showing a field that hadn't moved. At Active a frontmost
    // window nobody was touching rebuilt the whole immediate-mode UI
    // sixty times a second and evaluated a fresh CPU field a frame,
    // which measured 32 seconds of CPU in 35 seconds of idle on the
    // default smoke. 15 fps is what the scenes can show: no body in
    // any of them moves more than one of its own texels a field
    // (frame_activity.h has the arithmetic).
    FrameSignals backdrop;
    backdrop.backdrop = true;
    for (std::uint64_t callback : {8333u, 16667u}) {
        const CadenceRun run = run_callbacks(backdrop, callback);
        std::printf("backdrop alone, %llu us callbacks: %d frames, %d fields, "
                    "worst gap %llu us in ten seconds\n",
                    static_cast<unsigned long long>(callback), run.frames,
                    run.fields,
                    static_cast<unsigned long long>(run.worst_gap_us));
        // Fifteen a second on both displays, evenly paced, and a field
        // on every one of those frames -- a frame that redraws the same
        // texture is the waste this cadence exists to stop.
        CHECK(run.frames >= 148);
        CHECK(run.frames <= 153);
        CHECK(run.fields == run.frames);
        CHECK(run.worst_gap_us <= 70000);
    }
    // Jitter doesn't unpace it. An interval of exactly eight callbacks
    // would alternate 67 and 75 ms, which is the judder a slow cadence
    // can least afford.
    const CadenceRun jittered = run_callbacks(backdrop, 8333, 1200);
    std::printf("  jittered 120 Hz: %d frames, worst gap %llu us\n",
                jittered.frames,
                static_cast<unsigned long long>(jittered.worst_gap_us));
    CHECK(jittered.frames >= 148);
    CHECK(jittered.frames <= 153);
    CHECK(jittered.worst_gap_us <= 70000);

    FrameActivityPolicy policy;
    policy.rendered(0);
    const auto early = policy.decide(16666, backdrop);
    CHECK(!early.render);
    CHECK(early.cadence == FrameCadence::Backdrop);
    CHECK(hanabi::contains(early.activity, FrameActivity::Backdrop));
    CHECK(policy.decide(66664, backdrop).render);

    // Anything real on screen still gets the display's rate, and the
    // field doesn't come with it: a scroll or a streaming turn holds
    // sixty frames a second and fifteen fields, where the shipped
    // shell requested one whenever the clock had moved.
    for (int kind = 0; kind < 4; ++kind) {
        FrameSignals busy = backdrop;
        if (kind == 0) busy.animation = true;
        if (kind == 1) busy.streaming = true;
        if (kind == 2) busy.scrolling = true;
        if (kind == 3) busy.dragging = true;
        const CadenceRun run = run_callbacks(busy, 8333);
        CHECK(run.frames >= 590);
        CHECK(run.fields >= 148);
        CHECK(run.fields <= 153);
    }
    // A caret or a timer beside the backdrop gets the backdrop's
    // cadence rather than the slower Periodic, so a blink deadline
    // isn't later than it was on a still window.
    FrameSignals caret = backdrop;
    caret.caret = true;
    FrameActivityPolicy caretPolicy;
    caretPolicy.rendered(0);
    CHECK(caretPolicy.decide(8333, caret).cadence == FrameCadence::Backdrop);
    // Sporadic immediate wakes can't talk the workers into more: input
    // on every callback for ten seconds is still under seventeen
    // fields a second per palette.
    FrameSignals hammered = backdrop;
    hammered.pointer_input = true;
    const CadenceRun loud = run_callbacks(hammered, 8333);
    std::printf("  input every callback: %d frames, %d fields\n", loud.frames,
                loud.fields);
    CHECK(loud.frames >= 1200);
    CHECK(loud.fields <= 170);
    // The controls, which are the two shipped defects: no signal is
    // the slideshow, and Active is the core.
    CHECK(run_callbacks({}, 8333).frames <= 25);
    FrameSignals active;
    active.animation = true;
    CHECK(run_callbacks(active, 8333).frames >= 590);
}

static void a_pending_click_wakes_on_the_next_callback() {
    // HandleClicks runs after layout, so the tap that landed in the
    // last frame is only readable in the next one. With the backdrop
    // still that frame used to be the idle pulse, up to half a second
    // later, and rows and cards looked dead.
    FrameSignals click;
    click.pending_click = true;
    FrameActivityPolicy policy;
    policy.rendered(0);
    const auto d = policy.decide(8333, click);
    CHECK(d.render);
    CHECK(hanabi::contains(d.activity, FrameActivity::PendingClick));
    policy.rendered(8333);
    // That frame consumed it -- HandleClicks clears down on every
    // entity it visits -- so the loop is idle again at once rather
    // than held awake by a click that already happened.
    CHECK(!policy.decide(16666, {}).render);
    CHECK(run_callbacks({}, 8333).frames <= 25);

    // The control is the shipped loop over the same second: the tap
    // lands just after a frame and nothing draws until the pulse.
    const auto first_frame_after = [](bool signal) {
        FrameActivityPolicy idle;
        idle.rendered(0);
        for (std::uint64_t now = 8333; now <= 1000000; now += 8333) {
            FrameSignals s;
            s.pending_click = signal;
            if (idle.decide(now, s).render) return static_cast<int>(now / 1000);
        }
        return -1;
    };
    std::printf("pending click: next frame at %d ms, %d ms without the signal\n",
                first_frame_after(true), first_frame_after(false));
    CHECK(first_frame_after(true) <= 9);
    CHECK(first_frame_after(false) >= 490);

    // A drag listener isn't this. Its down is a level for as long as
    // the button is held, so the collector puts it in `dragging`:
    // sixty frames a second while a hand holds still, not a frame on
    // every display callback.
    FrameSignals held;
    held.dragging = true;
    const CadenceRun drag = run_callbacks(held, 8333);
    CHECK(drag.frames >= 590);
    CHECK(drag.frames <= 610);
    CHECK(run_callbacks(click, 8333).frames >= 1200);  // what immediate means
}

// A sidebar fold, driven the way the windowed loop drives it: the toggle
// flips the state at the end of a rendered frame (the sidebar's system
// runs after the layout system), callbacks arrive at 120 Hz, dt is capped
// at a tenth of a second, and the tween is 0.18 s of smoothstep. Returns
// when the first frame of the fold drew, how far into the tween it already
// was, and how many frames the fold got.
struct Fold { int first_ms; float first_t; int frames; int done_ms; };
static Fold run_fold(bool collapsed, bool pending_counts) {
    FrameActivityPolicy policy;
    policy.rendered(0);
    bool anim_collapsed = !collapsed;
    float anim_t = 1.0f;
    std::uint64_t last = 0;
    Fold out{-1, 0.0f, 0, -1};
    for (std::uint64_t now = 8333; now < 3000000; now += 8333) {
        FrameSignals s;
        s.animation = pending_counts
                          ? hanabi::sidebar_fold_due(collapsed, anim_collapsed, anim_t)
                          : anim_t < 1.0f;
        if (!policy.decide(now, s).render) continue;
        float dt = static_cast<float>(now - last) / 1000000.0f;
        if (dt > 0.1f) dt = 0.1f;
        last = now;
        policy.rendered(now);
        if (collapsed != anim_collapsed) {
            anim_collapsed = collapsed;
            anim_t = 0.0f;
        }
        if (anim_t < 1.0f) {
            anim_t += dt / 0.18f;
            if (anim_t > 1.0f) anim_t = 1.0f;
            ++out.frames;
            if (out.first_ms < 0) {
                out.first_ms = static_cast<int>(now / 1000);
                out.first_t = anim_t;
            }
            if (anim_t >= 1.0f) {
                out.done_ms = static_cast<int>(now / 1000);
                return out;
            }
        }
    }
    return out;
}

static void a_sidebar_fold_starts_on_the_next_frame() {
    for (bool collapsed : {true, false}) {
        const Fold fold = run_fold(collapsed, true);
        std::printf("fold collapsed=%d first=%dms t=%.3f frames=%d done=%dms\n",
                    collapsed ? 1 : 0, fold.first_ms, fold.first_t, fold.frames,
                    fold.done_ms);
        // The animation's own cadence, not the idle pulse's: a first
        // frame inside one active interval, a small first step, and
        // enough frames for the tween to read as motion.
        CHECK(fold.first_ms > 0 && fold.first_ms <= 20);
        CHECK(fold.first_t < 0.15f);
        CHECK(fold.frames >= 10);
        CHECK(fold.done_ms <= 220);
        // The control is the shipped defect: the tween's own progress was
        // the only signal, and a fold that hadn't started had none.
        const Fold old = run_fold(collapsed, false);
        std::printf("  old signal first=%dms t=%.3f frames=%d done=%dms\n",
                    old.first_ms, old.first_t, old.frames, old.done_ms);
        CHECK(old.first_ms >= 490);
        CHECK(old.first_t > 0.5f);
        CHECK(old.frames <= 6);
    }
}

static void callback_jitter_does_not_halve_the_active_cadence() {
    // 120 Hz callbacks arriving a millisecond early or late in turns.
    // With the interval at exactly two periods this read about 46 fps in
    // the windowed loop; it has to read sixty.
    FrameActivityPolicy policy;
    int frames = 0;
    FrameSignals s;
    s.animation = true;  // the backdrop has its own cadence now
    for (int i = 0; i < 1200; ++i) {
        const std::uint64_t now = static_cast<std::uint64_t>(i) * 8333 +
                                  (i % 2 == 0 ? 1200 : 0);
        if (policy.decide(now, s).render) {
            ++frames;
            policy.rendered(now);
        }
    }
    std::printf("jittered 120 Hz: %d frames in ten seconds\n", frames);
    CHECK(frames >= 580);
}

// Nobody read the element holders, so a spinner on screen got the idle
// pulse. A fast piece that drew last frame is due; one that stopped
// drawing isn't, which is what keeps a scrolled-away card from holding
// the loop awake.
static void an_element_spinner_on_screen_earns_the_periodic_cadence() {
    hanabi::element_clock::holders() = {};
    CHECK(!hanabi::element_clock::fast_due(10));
    hanabi::element_clock::hold(10, true);
    CHECK(hanabi::element_clock::fast_due(10));
    CHECK(hanabi::element_clock::fast_due(11));   // the counter moved on
    CHECK(!hanabi::element_clock::fast_due(12));  // it didn't draw again
    FrameSignals s;
    s.timer = hanabi::element_clock::fast_due(11);
    CHECK(run_for_one_second(s) >= 10);
    hanabi::element_clock::holders() = {};
    hanabi::element_clock::hold(20, false);  // an ago token isn't fast
    CHECK(!hanabi::element_clock::fast_due(21));
}

int main() {
    startup_draws_immediately();
    fully_idle_draws_two_safety_frames_per_second();
    pointer_input_wakes_on_the_next_callback();
    key_input_wakes_on_the_next_callback();
    active_work_stays_at_sixty_frames_per_second();
    periodic_work_stays_at_ten_frames_per_second();
    external_transitions_wake_immediately();
    fixed_ten_fps_prototype_adds_visible_input_latency();
    caret_scroll_and_stream_keep_their_cadence();
    thinking_does_not_wake_frames();
    an_element_spinner_on_screen_earns_the_periodic_cadence();
    split_and_native_notification_wake_in_one_callback();
    lazy_cache_and_search_transitions_wake();
    lifecycle_transitions_wake_without_idle_delay();
    legacy_mode_rebuilds_every_callback();
    a_tooltip_dwell_gets_frames_to_finish_counting();
    the_windowed_merge_carries_every_signal();
    a_hovered_tooltip_reveals_on_the_windowed_cadence();
    an_animated_backdrop_gets_its_own_cadence();
    a_pending_click_wakes_on_the_next_callback();
    a_sidebar_fold_starts_on_the_next_frame();
    callback_jitter_does_not_halve_the_active_cadence();
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
