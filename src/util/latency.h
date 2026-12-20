#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hanabi::latency {

enum class Outcome {
    UiAppears,
    UiDisappears,
    TextAppears,
    TextDisappears,
    FocusGained,
    FocusLost,
    PressHeld,
    HoverHeld,
};

enum class Phase {
    AwaitingBaseline,
    AwaitingEvent,
    AwaitingInk,
    Settled,
    Failed,
};

inline constexpr int kInkTolerance = 24;
inline constexpr int kInkFloor = 40;
inline constexpr long kDeadlineFrames = 600;
inline constexpr long kRenderLagFrames = 0;

struct Frame {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> luma;

    static Frame from_rgba(int width, int height, const std::uint8_t* rgba,
                           std::size_t bytes) {
        Frame out;
        const std::size_t pixels = width > 0 && height > 0
                                       ? static_cast<std::size_t>(width) *
                                             static_cast<std::size_t>(height)
                                       : 0;
        if (rgba == nullptr || pixels == 0 || bytes != pixels * 4) return out;
        out.width = width;
        out.height = height;
        out.luma.resize(pixels);
        for (std::size_t i = 0; i < pixels; ++i) {
            const std::size_t p = i * 4;
            out.luma[i] = static_cast<std::uint8_t>(
                (77u * rgba[p] + 150u * rgba[p + 1] + 29u * rgba[p + 2]) >> 8u);
        }
        return out;
    }

    bool valid() const {
        return width > 0 && height > 0 &&
               luma.size() == static_cast<std::size_t>(width) *
                                  static_cast<std::size_t>(height);
    }

    bool flat() const {
        return !valid() ||
               std::all_of(luma.begin() + 1, luma.end(),
                           [first = luma.front()](std::uint8_t value) {
                               return value == first;
                           });
    }

    int background() const {
        std::array<int, 256> histogram{};
        for (std::uint8_t value : luma) ++histogram[value];
        return static_cast<int>(std::distance(
            histogram.begin(),
            std::max_element(histogram.begin(), histogram.end())));
    }

    int ink() const {
        if (!valid()) return 0;
        const int ground = background();
        return static_cast<int>(std::count_if(
            luma.begin(), luma.end(), [ground](std::uint8_t value) {
                return std::abs(static_cast<int>(value) - ground) >
                       kInkTolerance;
            }));
    }

    Frame crop(int x, int y, int w, int h) const {
        Frame out;
        if (!valid()) return out;
        const int x0 = std::max(0, x), y0 = std::max(0, y);
        const int x1 = std::min(width, x + w), y1 = std::min(height, y + h);
        if (x1 <= x0 || y1 <= y0) return out;
        out.width = x1 - x0;
        out.height = y1 - y0;
        out.luma.reserve(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));
        for (int row = y0; row < y1; ++row)
            out.luma.insert(out.luma.end(),
                            luma.begin() + static_cast<std::ptrdiff_t>(row) * width + x0,
                            luma.begin() + static_cast<std::ptrdiff_t>(row) * width + x1);
        return out;
    }
};

struct FrameRequest {
    std::uint64_t asked = 0;      // tickets handed out
    std::uint64_t served = 0;     // the ticket the held frame answers
    std::optional<Frame> frame;
    bool armed = false;           // a capture is owed after the next present
};
inline FrameRequest& frame_request() {
    static FrameRequest r;
    return r;
}
inline std::uint64_t request_frame() {
    FrameRequest& r = frame_request();
    r.armed = true;
    return ++r.asked;
}
inline bool frame_wanted() { return frame_request().armed; }
inline void frame_captured(std::optional<Frame> frame) {
    FrameRequest& r = frame_request();
    r.frame = std::move(frame);
    r.served = r.asked;
    r.armed = false;
}
inline const Frame* frame_for(std::uint64_t ticket) {
    const FrameRequest& r = frame_request();
    if (r.served < ticket || !r.frame || !r.frame->valid()) return nullptr;
    return &*r.frame;
}

struct Difference {
    int changed = 0;
    int ink_gained = 0;
    int ink_lost = 0;
};

inline std::optional<Difference> difference(const Frame& before,
                                            const Frame& after) {
    if (!before.valid() || !after.valid() || before.width != after.width ||
        before.height != after.height ||
        before.luma.size() != after.luma.size())
        return std::nullopt;
    const int beforeGround = before.background();
    const int afterGround = after.background();
    Difference out;
    for (std::size_t i = 0; i < before.luma.size(); ++i) {
        const int a = before.luma[i];
        const int b = after.luma[i];
        if (std::abs(a - b) <= kInkTolerance) continue;
        ++out.changed;
        const bool beforeInk = std::abs(a - beforeGround) > kInkTolerance;
        const bool afterInk = std::abs(b - afterGround) > kInkTolerance;
        if (!beforeInk && afterInk) ++out.ink_gained;
        if (beforeInk && !afterInk) ++out.ink_lost;
    }
    return out;
}

struct Reading {
    std::uint64_t event_to_ink_us = 0;
    std::uint64_t probe_us = 0;
    long frames = -1;
    int changed = 0;
    int ink_gained = 0;
    int ink_lost = 0;
    int required_ink = 0;
    int ink_before = 0;
    int ink_after = 0;
};

struct Watch {
    std::string label;
    Outcome outcome = Outcome::UiAppears;
    std::string target;
    Phase phase = Phase::AwaitingBaseline;
    Frame baseline;
    Frame previous;
    long previous_frame = -1;
    std::uint64_t event_at_us = 0;
    long event_frame = -1;
    long first_probe_frame = -1;
    bool outcome_seen = false;
    long outcome_frame = -1;
    bool ink_seen = false;
    std::optional<Reading> reading;
    std::string failure;
    bool reported = false;
};

inline std::uint64_t now_us() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// The paint a frame has to show is its changed pixels, whatever the
// outcome's direction. Gained and lost stay in the reading as diagnostics,
// but they can't carry the gate: both classify a pixel against its frame's
// modal luma, and under a backdrop that classification says nothing about
// whether ink arrived. The smoke is most of the window and sits far from
// the modal value, so an opaque dock growing its shelf over it -- a pasted
// chip appearing, exactly the feedback being timed -- reads as 33,343
// pixels of ink lost and ten gained. Revealing the backdrop by closing a
// panel inverts it. A press or hover was the first case of the same
// lesson: it repaints a control that was already ink, so it gains none,
// and counting only gained pixels passed while the disabled send disc sat
// within tolerance of its ground and failed when its correct token made it
// visible at rest.
//
// Direction never attributed the pixels to the target anyway; it filtered
// them by an unrelated ground. What keeps the gate honest is the
// conjunction around this count, and none of it moves: the target must
// start in the opposite state, the basis is the immediately preceding
// presented frame, the named outcome must be reached on the very frame
// whose paint is counted, and the floor sits above a caret. Nothing
// happening still paints nothing, an outcome banked on a quiet frame
// still isn't settled by later paint, and paint before the outcome still
// settles nothing. The limit worth naming is that a whole-frame count
// can't separate the target's paint from unrelated paint on that same
// frame -- direction couldn't either, and cropping could, but the text and
// disappearance targets have no rect this header can reach today.
inline int required_ink(const Difference& difference) {
    return difference.changed;
}

inline bool expects_present(Outcome outcome) {
    return outcome == Outcome::UiAppears || outcome == Outcome::TextAppears ||
           outcome == Outcome::FocusGained || outcome == Outcome::PressHeld ||
           outcome == Outcome::HoverHeld;
}

inline std::vector<Watch>& watches() {
    static std::vector<Watch> value;
    return value;
}

inline long& presented_frames() {
    static long value = 0;
    return value;
}

inline bool outcome_within_render_lag(const Watch& watch) {
    return watch.outcome_frame >= 0 &&
           presented_frames() - watch.outcome_frame <= kRenderLagFrames;
}

// ---------------------------------------------------------------------------
// WHAT THE INK TERM IS MEASURED AGAINST.
//
// The question the ink term answers is what the frame under the outcome
// PAINTED, so the comparison basis is the frame presented immediately before
// it -- never the pre-event baseline. A baseline comparison carries every
// earlier unrelated repaint forever: a caret blink, a hover, the other pane
// redrawing, all of them still sitting in the difference on a frame that
// painted nothing of its own. An outcome-only frame then settles a reading out
// of ink the named target never produced, and the arm passes green describing
// paint that belongs to something else.
//
// This is the association kRenderLagFrames already states in time, now read in
// space as well. The eligible window is kRenderLagFrames + 1 presented frames
// wide, and at 0 that is exactly one frame -- so its origin is the frame
// before it, and the basis is the previous frame. A positive lag would have to
// retain the window's ORIGIN frame here instead, which is one more reason the
// constant is pinned rather than left to judgement.
//
// The basis is refreshed from whichever frames were actually read back. A
// readback that failed leaves it behind, which is not a basis this instrument
// will quietly measure against; the crediting site checks that the retained
// frame really is the immediately preceding one.
// ---------------------------------------------------------------------------
inline void adopt_basis(Watch& watch, const std::optional<Frame>& frame) {
    if (!frame.has_value() || !frame->valid()) return;
    watch.previous = *frame;
    watch.previous_frame = presented_frames();
}

inline Watch* find(std::string_view label) {
    for (auto& watch : watches())
        if (watch.label == label) return &watch;
    return nullptr;
}

inline Watch* active() {
    for (auto& watch : watches())
        if (!watch.reported) return &watch;
    return nullptr;
}

inline std::optional<std::string> arm(std::string label, Outcome outcome,
                                      std::string target, bool target_present) {
    if (find(label) != nullptr)
        return std::string("duplicate arm '") + label + "'";
    if (active() != nullptr)
        return std::string("another latency arm is still active");
    if (target_present == expects_present(outcome)) {
        return target_present
                   ? std::string("'") + target + "' is ALREADY present"
                   : std::string("'") + target + "' is ALREADY absent";
    }
    Watch watch;
    watch.label = std::move(label);
    watch.outcome = outcome;
    watch.target = std::move(target);
    watches().push_back(std::move(watch));
    return std::nullopt;
}

enum class EventResult { Ignored, Fired, Failed };

inline EventResult event_queued(std::uint64_t timestamp_us = now_us()) {
    Watch* watch = active();
    if (watch == nullptr || watch->phase == Phase::Settled ||
        watch->phase == Phase::Failed)
        return EventResult::Ignored;
    if (watch->phase == Phase::AwaitingBaseline) {
        watch->phase = Phase::Failed;
        watch->failure = "input event arrived before the pixel baseline";
        return EventResult::Failed;
    }
    if (watch->phase != Phase::AwaitingEvent) return EventResult::Ignored;
    watch->event_at_us = timestamp_us;
    watch->event_frame = presented_frames();
    watch->phase = Phase::AwaitingInk;
    return EventResult::Fired;
}

inline bool trace_on() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_LATENCY_TRACE");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    return on;
}

inline bool awaiting_delivery() {
    const Watch* watch = active();
    return watch != nullptr && watch->phase == Phase::AwaitingInk &&
           watch->first_probe_frame < 0;
}

inline void input_delivered(int effect_lag_frames = 0) {
    Watch* watch = active();
    if (watch != nullptr && watch->phase == Phase::AwaitingInk)
        watch->first_probe_frame =
            presented_frames() + 1 + std::max(0, effect_lag_frames);
}

// A probe on EVERY presented frame a live watch sees, not only from the first
// frame that could carry the effect. The basis for that first frame is the
// frame before it, and which frame that is only becomes knowable when the
// input is delivered -- by then the frame before it is already gone, so there
// is no going back to read it. Probing from the baseline forward is what makes
// the first candidate frame measurable on the same terms as every later one.
inline bool needs_probe() {
    const Watch* watch = active();
    return watch != nullptr && (watch->phase == Phase::AwaitingBaseline ||
                                watch->phase == Phase::AwaitingEvent ||
                                (watch->phase == Phase::AwaitingInk &&
                                 !watch->reading.has_value()));
}

inline void fail(Watch& watch, std::string message) {
    watch.phase = Phase::Failed;
    watch.failure = std::move(message);
    watch.baseline = {};
    watch.previous = {};
}

template<typename OutcomeFn>
inline void presented(std::optional<Frame> frame, std::uint64_t confirmed_at_us,
                      std::uint64_t probe_us, OutcomeFn&& outcome_reached) {
    ++presented_frames();
    Watch* watch = active();
    if (watch == nullptr || watch->phase == Phase::Settled ||
        watch->phase == Phase::Failed)
        return;

    if (watch->phase == Phase::AwaitingBaseline) {
        if (!frame.has_value() || !frame->valid() || frame->flat() ||
            frame->ink() < kInkFloor) {
            fail(*watch, "pixel baseline was unreadable");
            return;
        }
        adopt_basis(*watch, frame);
        watch->baseline = std::move(*frame);
        watch->phase = Phase::AwaitingEvent;
        return;
    }

    if (watch->phase == Phase::AwaitingEvent) {
        adopt_basis(*watch, frame);
        return;
    }

    if (outcome_reached(*watch)) {
        watch->outcome_seen = true;
        watch->outcome_frame = presented_frames();
    }
    if (watch->first_probe_frame < 0 ||
        presented_frames() < watch->first_probe_frame) {
        adopt_basis(*watch, frame);
        return;
    }
    if (!watch->reading.has_value()) {
        if (!frame.has_value() || !frame->valid() || frame->flat()) {
            fail(*watch, "first-ink pixel probe was unreadable");
            return;
        }
        if (watch->previous_frame != presented_frames() - 1) {
            fail(*watch, "the frame before the first-ink probe was never read");
            return;
        }
        const auto delta = difference(watch->previous, *frame);
        if (!delta.has_value()) {
            fail(*watch, "first-ink pixel probe changed shape");
            return;
        }
        const int requiredInk = required_ink(*delta);
        const bool inkNow =
            requiredInk >= kInkFloor && frame->ink() >= kInkFloor;
        watch->ink_seen = watch->ink_seen || inkNow;
        if (trace_on())
            std::fprintf(stderr, "[latency] %s frame +%lld: gained=%d lost=%d required=%d outcome=%d\n",
                         watch->label.c_str(),
                         static_cast<long long>(presented_frames() - watch->event_frame), delta->ink_gained,
                         delta->ink_lost, requiredInk, watch->outcome_seen ? 1 : 0);
        if (inkNow && outcome_within_render_lag(*watch)) {
            Reading reading;
            reading.event_to_ink_us = confirmed_at_us - watch->event_at_us;
            reading.probe_us = probe_us;
            reading.frames = presented_frames() - watch->event_frame;
            reading.changed = delta->changed;
            reading.ink_gained = delta->ink_gained;
            reading.ink_lost = delta->ink_lost;
            reading.required_ink = requiredInk;
            reading.ink_before = watch->baseline.ink();
            reading.ink_after = frame->ink();
            watch->reading = reading;
            watch->baseline = {};
            watch->previous = {};
            watch->previous_frame = -1;
        } else {
            adopt_basis(*watch, frame);
        }
    }

    if (watch->reading.has_value() && watch->outcome_seen) {
        watch->phase = Phase::Settled;
        return;
    }
    if (presented_frames() - watch->event_frame > kDeadlineFrames) {
        fail(*watch, watch->ink_seen
                         ? "first ink appeared but the required outcome did not"
                         : "the deadline passed without first ink");
    }
}

inline std::string unresolved_reason(const Watch& watch) {
    if (watch.phase == Phase::Failed) return watch.failure;
    if (watch.phase == Phase::AwaitingBaseline)
        return "the pixel baseline was never presented";
    if (watch.phase == Phase::AwaitingEvent)
        return "no input event timestamp was recorded";
    if (!watch.ink_seen) return "no first ink was rendered";
    if (!watch.outcome_seen)
        return "first ink rendered but the required outcome did not";
    if (!watch.reading.has_value())
        return "the required outcome arrived with no ink of its own";
    return "the measurement did not settle";
}

inline void mark_reported(Watch& watch) { watch.reported = true; }

inline void reset() {
    watches().clear();
    presented_frames() = 0;
}

}  // namespace hanabi::latency
