#include <array>
#include <cstdio>
#include <initializer_list>
#include <vector>

#include "../../src/util/latency.h"

static int failures = 0;
#define CHECK(value)                                               \
    do {                                                           \
        if (!(value)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #value, __LINE__); \
            ++failures;                                            \
        }                                                          \
    } while (false)

namespace latency = hanabi::latency;

struct Block {
    int x;
    int y;
    int width;
    int height;
};

static constexpr Block kPermanent{2, 2, 8, 12};
static constexpr Block kCaret{20, 10, 2, 17};
static constexpr Block kNewGlyph{30, 10, 8, 12};
static constexpr Block kRemovableGlyph{50, 10, 8, 12};

static latency::Frame frame(std::initializer_list<Block> blocks, int width = 80,
                            int height = 40) {
    std::vector<std::uint8_t> rgba(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4,
        240);
    for (std::size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    for (const Block block : blocks)
        for (int y = block.y; y < block.y + block.height; ++y)
            for (int x = block.x; x < block.x + block.width; ++x) {
                const std::size_t offset =
                    (static_cast<std::size_t>(y) * width + x) * 4;
                rgba[offset] = rgba[offset + 1] = rgba[offset + 2] = 20;
            }
    return latency::Frame::from_rgba(width, height, rgba.data(), rgba.size());
}

static void test_directional_pixels_and_caret() {
    const auto base = frame({kPermanent});
    const auto caret = frame({kPermanent, kCaret});
    const auto glyph = frame({kPermanent, kNewGlyph});
    const auto same = latency::difference(base, base);
    const auto caretAppears = latency::difference(base, caret);
    const auto caretDisappears = latency::difference(caret, base);
    const auto glyphAppears = latency::difference(base, glyph);
    const auto glyphDisappears = latency::difference(glyph, base);

    CHECK(base.valid());
    CHECK(!base.flat());
    CHECK(base.ink() >= latency::kInkFloor);
    CHECK(same.has_value() && same->changed == 0 && same->ink_gained == 0 &&
          same->ink_lost == 0);
    CHECK(caretAppears.has_value() && caretAppears->changed == 34 &&
          caretAppears->ink_gained == 34 && caretAppears->ink_lost == 0);
    CHECK(caretDisappears.has_value() && caretDisappears->changed == 34 &&
          caretDisappears->ink_gained == 0 && caretDisappears->ink_lost == 34);
    CHECK(latency::kInkFloor > 34);
    CHECK(glyphAppears.has_value() && glyphAppears->ink_gained == 96 &&
          glyphAppears->ink_lost == 0);
    CHECK(glyphDisappears.has_value() && glyphDisappears->ink_gained == 0 &&
          glyphDisappears->ink_lost == 96);
    CHECK(!latency::difference(base, frame({kPermanent}, 81, 40)).has_value());
}

static void test_every_outcome_counts_the_frames_changed_paint() {
    using latency::Outcome;
    const std::array present = {Outcome::UiAppears, Outcome::TextAppears,
                                Outcome::FocusGained, Outcome::PressHeld,
                                Outcome::HoverHeld};
    const std::array absent = {Outcome::UiDisappears, Outcome::TextDisappears,
                               Outcome::FocusLost};
    static_assert(present.size() + absent.size() ==
                      static_cast<std::size_t>(Outcome::HoverHeld) + 1,
                  "every Outcome must be in exactly one expectation array");
    // Changed isn't gained plus lost: a pixel can move from one ink to
    // another, or stay inside the modal band while still being repainted.
    const latency::Difference values{200, 71, 83};

    CHECK(latency::required_ink(values) == 200);
    for (const Outcome outcome : present) CHECK(latency::expects_present(outcome));
    for (const Outcome outcome : absent) CHECK(!latency::expects_present(outcome));
}

static void test_paint_against_the_modal_background_settles_every_outcome() {
    using latency::Outcome;
    const std::array outcomes = {
        Outcome::UiAppears,      Outcome::UiDisappears, Outcome::TextAppears,
        Outcome::TextDisappears, Outcome::FocusGained,  Outcome::FocusLost,
        Outcome::PressHeld,      Outcome::HoverHeld,
    };
    static_assert(outcomes.size() ==
                      static_cast<std::size_t>(Outcome::HoverHeld) + 1,
                  "every Outcome must be exercised here");

    for (const Outcome outcome : outcomes) {
        const bool present = latency::expects_present(outcome);
        latency::reset();
        CHECK(
            !latency::arm("direction", outcome, "target", !present).has_value());
        latency::presented(frame({kPermanent, kRemovableGlyph}), 100, 4,
                           [](const latency::Watch&) { return false; });
        CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
        latency::input_delivered();
        // The backdrop cases. A target that arrives as an opaque ground
        // over pixels far from the modal luma loses ink by the old
        // classification, and a target that leaves by revealing those
        // pixels gains it; a press or hover repaints ink that was already
        // there. Every one of them painted, and the named outcome arrived
        // on this frame, so every one settles here.
        latency::presented(
            present ? frame({kPermanent})
                    : frame({kPermanent, kRemovableGlyph, kNewGlyph}),
            2'000, 50, [](const latency::Watch&) { return true; });
        auto* watch = latency::find("direction");
        CHECK(watch != nullptr && watch->phase == latency::Phase::Settled);
        CHECK(watch != nullptr && watch->reading.has_value());
        if (watch != nullptr && watch->reading.has_value()) {
            CHECK(watch->reading->frames == 1);
            CHECK(watch->reading->changed == 96);
            CHECK(watch->reading->required_ink == watch->reading->changed);
            CHECK((present ? watch->reading->ink_gained
                           : watch->reading->ink_lost) == 0);
        }
    }
}

static void test_a_real_caret_alone_never_satisfies_any_outcome() {
    using latency::Outcome;
    const std::array outcomes = {
        Outcome::UiAppears,      Outcome::UiDisappears, Outcome::TextAppears,
        Outcome::TextDisappears, Outcome::FocusGained,  Outcome::FocusLost,
        Outcome::PressHeld,      Outcome::HoverHeld,
    };
    static_assert(outcomes.size() ==
                      static_cast<std::size_t>(Outcome::HoverHeld) + 1,
                  "every Outcome must be exercised here");

    // A caret blink is 34 changed pixels whichever way it goes, and the
    // floor is what keeps it from carrying an outcome that painted
    // nothing of its own. Both blinks run against every outcome.
    for (const Outcome outcome : outcomes) {
        for (const bool caretLeaves : {true, false}) {
            latency::reset();
            CHECK(!latency::arm("caret", outcome, "target",
                                !latency::expects_present(outcome))
                       .has_value());
            latency::presented(
                caretLeaves ? frame({kPermanent, kCaret}) : frame({kPermanent}),
                100, 4, [](const latency::Watch&) { return false; });
            CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
            latency::input_delivered();
            latency::presented(
                caretLeaves ? frame({kPermanent})
                            : frame({kPermanent, kCaret}),
                2'000, 50, [](const latency::Watch&) { return true; });
            auto* watch = latency::find("caret");
            CHECK(watch != nullptr && !watch->ink_seen);
            CHECK(watch != nullptr && !watch->reading.has_value());
        }
    }
}

static void test_refusals_and_unresolved_results() {
    latency::reset();
    CHECK(latency::arm("present", latency::Outcome::UiAppears, "panel", true)
              .value()
              .find("ALREADY present") != std::string::npos);
    CHECK(latency::arm("gone", latency::Outcome::UiDisappears, "panel", false)
              .value()
              .find("ALREADY absent") != std::string::npos);

    latency::reset();
    CHECK(
        !latency::arm("duplicate", latency::Outcome::UiAppears, "panel", false)
             .has_value());
    CHECK(latency::arm("duplicate", latency::Outcome::UiAppears, "panel", false)
              .value()
              .find("duplicate arm") != std::string::npos);

    latency::reset();
    CHECK(
        !latency::arm("no_outcome", latency::Outcome::UiAppears, "panel", false)
             .has_value());
    latency::presented(frame({kPermanent}), 100, 2,
                       [](const latency::Watch&) { return false; });
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();
    latency::presented(frame({kPermanent, kNewGlyph}), 2'000, 50,
                       [](const latency::Watch&) { return false; });
    auto* noOutcome = latency::find("no_outcome");
    CHECK(noOutcome != nullptr && noOutcome->ink_seen);
    CHECK(noOutcome != nullptr && !noOutcome->reading.has_value());
    if (noOutcome != nullptr)
        CHECK(latency::unresolved_reason(*noOutcome).find("outcome") !=
              std::string::npos);

    latency::reset();
    CHECK(!latency::arm("no_ink", latency::Outcome::UiAppears, "panel", false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2,
                       [](const latency::Watch&) { return false; });
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();
    latency::presented(frame({kPermanent}), 2'000, 50,
                       [](const latency::Watch&) { return true; });
    auto* noInk = latency::find("no_ink");
    CHECK(noInk != nullptr && !noInk->reading.has_value());
    if (noInk != nullptr)
        CHECK(latency::unresolved_reason(*noInk).find("no first ink") !=
              std::string::npos);

    latency::reset();
    CHECK(
        !latency::arm("unreadable", latency::Outcome::UiAppears, "panel", false)
             .has_value());
    latency::Frame flat;
    flat.width = 2;
    flat.height = 2;
    flat.luma = {240, 240, 240, 240};
    latency::presented(std::move(flat), 100, 2,
                       [](const latency::Watch&) { return false; });
    auto* unreadable = latency::find("unreadable");
    CHECK(unreadable != nullptr && unreadable->phase == latency::Phase::Failed);
}

static void test_event_and_delivery_boundaries() {
    latency::reset();
    CHECK(!latency::arm("delayed", latency::Outcome::UiAppears, "panel", false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2,
                       [](const latency::Watch&) { return false; });
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::presented(frame({kPermanent, kNewGlyph}), 2'000, 50,
                       [](const latency::Watch&) { return true; });
    auto* delayed = latency::find("delayed");
    CHECK(delayed != nullptr && !delayed->reading.has_value());
    latency::input_delivered(1);
    // The instrument probes every frame a live watch sees, so the frame before
    // the first one that can carry the effect is a real read, and the effect's
    // own paint has to land on the frame being measured.
    latency::presented(frame({kPermanent, kNewGlyph}), 3'000, 50,
                       [](const latency::Watch&) { return true; });
    CHECK(delayed != nullptr && !delayed->reading.has_value());
    latency::presented(frame({kPermanent, kNewGlyph, kRemovableGlyph}), 4'000,
                       50, [](const latency::Watch&) { return true; });
    CHECK(delayed != nullptr && delayed->reading.has_value());
    if (delayed != nullptr && delayed->reading.has_value()) {
        CHECK(delayed->reading->frames == 3);
        CHECK(delayed->reading->event_to_ink_us == 3'000);
    }

    latency::reset();
    CHECK(!latency::arm("early", latency::Outcome::UiAppears, "panel", false)
               .has_value());
    CHECK(latency::event_queued(1'000) == latency::EventResult::Failed);
    auto* early = latency::find("early");
    CHECK(early != nullptr && early->phase == latency::Phase::Failed);
}

static void test_a_late_target_is_measured_at_the_target_not_the_first_ink() {
    latency::reset();
    bool outcome = false;
    const auto reached = [&outcome](const latency::Watch&) { return outcome; };

    CHECK(!latency::arm("late_target", latency::Outcome::UiAppears, "panel",
                        false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2, reached);
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();

    latency::presented(frame({kPermanent, kNewGlyph}), 2'000, 50, reached);
    auto* watch = latency::find("late_target");
    CHECK(watch != nullptr && watch->ink_seen);
    CHECK(watch != nullptr && !watch->reading.has_value());
    latency::presented(frame({kPermanent, kNewGlyph}), 3'000, 50, reached);
    CHECK(watch != nullptr && !watch->reading.has_value());

    outcome = true;
    latency::presented(frame({kPermanent, kNewGlyph, kRemovableGlyph}), 4'000,
                       50, reached);
    CHECK(watch != nullptr && watch->phase == latency::Phase::Settled);
    CHECK(watch != nullptr && watch->reading.has_value());
    if (watch != nullptr && watch->reading.has_value()) {
        CHECK(watch->reading->frames == 3);
        CHECK(watch->reading->event_to_ink_us == 3'000);
    }
}

static void test_an_outcome_without_ink_is_not_settled_by_later_unrelated_ink() {
    latency::reset();
    bool outcome = false;
    const auto reached = [&outcome](const latency::Watch&) { return outcome; };

    CHECK(!latency::arm("outcome_then_unrelated_ink",
                        latency::Outcome::UiAppears, "panel", false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2, reached);
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();

    outcome = true;
    latency::presented(frame({kPermanent}), 2'000, 50, reached);
    auto* watch = latency::find("outcome_then_unrelated_ink");
    CHECK(watch != nullptr && watch->outcome_seen);
    CHECK(watch != nullptr && !watch->ink_seen);
    CHECK(watch != nullptr && !watch->reading.has_value());

    outcome = false;
    latency::presented(frame({kPermanent, kNewGlyph}), 3'000, 50, reached);
    CHECK(watch != nullptr && watch->ink_seen);
    CHECK(watch != nullptr && watch->phase != latency::Phase::Settled);
    CHECK(watch != nullptr && !watch->reading.has_value());
    if (watch != nullptr)
        CHECK(latency::unresolved_reason(*watch).find(
                  "the required outcome arrived with no ink of its own") !=
              std::string::npos);
}

static void test_unrelated_ink_before_the_outcome_is_not_the_targets_own() {
    latency::reset();
    bool outcome = false;
    const auto reached = [&outcome](const latency::Watch&) { return outcome; };

    CHECK(!latency::arm("unrelated_then_outcome", latency::Outcome::UiAppears,
                        "panel", false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2, reached);
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();

    latency::presented(frame({kPermanent, kNewGlyph}), 2'000, 50, reached);
    auto* watch = latency::find("unrelated_then_outcome");
    CHECK(watch != nullptr && watch->ink_seen);
    CHECK(watch != nullptr && !watch->outcome_seen);
    CHECK(watch != nullptr && !watch->reading.has_value());

    outcome = true;
    latency::presented(frame({kPermanent, kNewGlyph}), 3'000, 50, reached);
    CHECK(watch != nullptr && watch->outcome_seen);
    CHECK(watch != nullptr && watch->phase != latency::Phase::Settled);
    CHECK(watch != nullptr && !watch->reading.has_value());
    if (watch != nullptr)
        CHECK(latency::unresolved_reason(*watch).find(
                  "the required outcome arrived with no ink of its own") !=
              std::string::npos);

    latency::presented(frame({kPermanent, kNewGlyph, kRemovableGlyph}), 4'000,
                       50, reached);
    CHECK(watch != nullptr && watch->phase == latency::Phase::Settled);
    CHECK(watch != nullptr && watch->reading.has_value());
    if (watch != nullptr && watch->reading.has_value()) {
        CHECK(watch->reading->frames == 3);
        CHECK(watch->reading->required_ink == 96);
    }
}

static void test_paint_before_the_event_is_never_credited_to_the_target() {
    latency::reset();
    bool outcome = false;
    const auto reached = [&outcome](const latency::Watch&) { return outcome; };

    CHECK(!latency::arm("painted_before_event", latency::Outcome::UiAppears,
                        "panel", false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2, reached);
    latency::presented(frame({kPermanent, kNewGlyph}), 150, 2, reached);
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();

    outcome = true;
    latency::presented(frame({kPermanent, kNewGlyph}), 2'000, 50, reached);
    auto* watch = latency::find("painted_before_event");
    CHECK(watch != nullptr && watch->outcome_seen);
    CHECK(watch != nullptr && !watch->ink_seen);
    CHECK(watch != nullptr && !watch->reading.has_value());
    if (watch != nullptr)
        CHECK(latency::unresolved_reason(*watch) == "no first ink was rendered");
}

static void test_a_frame_whose_predecessor_went_unread_is_not_measured() {
    latency::reset();
    const auto reached = [](const latency::Watch&) { return true; };

    CHECK(!latency::arm("unread_basis", latency::Outcome::UiAppears, "panel",
                        false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2, reached);
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered(1);
    latency::presented(std::nullopt, 2'000, 0, reached);
    latency::presented(frame({kPermanent, kNewGlyph}), 3'000, 50, reached);

    auto* watch = latency::find("unread_basis");
    CHECK(watch != nullptr && watch->phase == latency::Phase::Failed);
    CHECK(watch != nullptr && !watch->reading.has_value());
    if (watch != nullptr)
        CHECK(latency::unresolved_reason(*watch) ==
              "the frame before the first-ink probe was never read");
}

static void test_ink_settles_only_inside_the_render_lag_window() {
    CHECK(latency::kRenderLagFrames == 0);

    for (long gap = 0; gap <= latency::kRenderLagFrames + 1; ++gap) {
        latency::reset();
        bool outcome = false;
        const auto reached = [&outcome](const latency::Watch&) {
            return outcome;
        };
        CHECK(!latency::arm("window", latency::Outcome::UiAppears, "panel",
                            false)
                   .has_value());
        latency::presented(frame({kPermanent}), 100, 2, reached);
        CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
        latency::input_delivered();

        outcome = true;
        latency::presented(frame({kPermanent}), 2'000, 50, reached);
        outcome = false;
        for (long idle = 1; idle < gap; ++idle)
            latency::presented(frame({kPermanent}), 2'500, 50, reached);
        outcome = gap == 0;
        latency::presented(frame({kPermanent, kNewGlyph}), 3'000, 50, reached);

        auto* watch = latency::find("window");
        CHECK(watch != nullptr &&
              (watch->phase == latency::Phase::Settled) ==
                  (gap <= latency::kRenderLagFrames));
    }
}

static void test_a_held_outcome_settles_on_the_frame_its_own_ink_lands() {
    latency::reset();
    int held = 0;
    const auto reached = [&held](const latency::Watch&) { return held > 0; };

    CHECK(!latency::arm("held", latency::Outcome::PressHeld, "button", false)
               .has_value());
    latency::presented(frame({kPermanent}), 100, 2, reached);
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();

    held = 3;
    latency::presented(frame({kPermanent}), 2'000, 50, reached);
    auto* watch = latency::find("held");
    CHECK(watch != nullptr && !watch->reading.has_value());
    --held;
    latency::presented(frame({kPermanent, kNewGlyph}), 3'000, 50, reached);
    CHECK(watch != nullptr && watch->phase == latency::Phase::Settled);
    if (watch != nullptr && watch->reading.has_value())
        CHECK(watch->reading->frames == 2);
}

static void test_an_opaque_surface_over_the_backdrop_settles_inside_the_window() {
    latency::reset();
    const auto reached = [](const latency::Watch&) { return true; };

    CHECK(!latency::arm("inside", latency::Outcome::UiAppears, "panel", false)
               .has_value());
    latency::presented(frame({kPermanent, kRemovableGlyph}), 100, 2, reached);
    CHECK(latency::event_queued(1'000) == latency::EventResult::Fired);
    latency::input_delivered();

    // The pasted chip in miniature: the target arrives on this frame as a
    // ground close to the modal luma, covering pixels that sat far from
    // it. The modal classification sees only ink lost, but the frame
    // plainly painted, so the arm settles inside the window.
    latency::presented(frame({kPermanent}), 2'000, 50, reached);
    auto* watch = latency::find("inside");
    CHECK(watch != nullptr && watch->ink_seen);
    CHECK(watch != nullptr && watch->phase == latency::Phase::Settled);
    if (watch != nullptr && watch->reading.has_value()) {
        CHECK(watch->reading->ink_gained == 0);
        CHECK(watch->reading->ink_lost == 96);
        CHECK(watch->reading->required_ink == 96);
    }
}

int main() {
    test_directional_pixels_and_caret();
    test_every_outcome_counts_the_frames_changed_paint();
    test_paint_against_the_modal_background_settles_every_outcome();
    test_a_real_caret_alone_never_satisfies_any_outcome();
    test_refusals_and_unresolved_results();
    test_event_and_delivery_boundaries();
    test_a_late_target_is_measured_at_the_target_not_the_first_ink();
    test_an_outcome_without_ink_is_not_settled_by_later_unrelated_ink();
    test_unrelated_ink_before_the_outcome_is_not_the_targets_own();
    test_paint_before_the_event_is_never_credited_to_the_target();
    test_a_frame_whose_predecessor_went_unread_is_not_measured();
    test_ink_settles_only_inside_the_render_lag_window();
    test_a_held_outcome_settles_on_the_frame_its_own_ink_lands();
    test_an_opaque_surface_over_the_backdrop_settles_inside_the_window();
    if (failures == 0) std::printf("OK\n");
    return failures == 0 ? 0 : 1;
}
