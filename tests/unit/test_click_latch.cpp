#include <cstdio>

#include "../../src/util/click_latch.h"

static int failures = 0;
#define CHECK(cond)                                                 \
    do {                                                            \
        if (!(cond)) {                                              \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                             \
        }                                                           \
    } while (0)

using hanabi::ClickLatch;
using hanabi::LatchedButton;

static void a_tap_between_frames_becomes_a_press_then_a_release() {
    ClickLatch latch;
    std::array<LatchedButton, 3> b;
    b[0] = {false, true, true};  // down and up before any frame sampled it
    latch.observe(b);
    CHECK(latch.pending());
    CHECK(!b[0].down);
    latch.present(b);
    CHECK(b[0].down && b[0].pressed && !b[0].released);
    // The next callback has no new edges; the release is already owed.
    std::array<LatchedButton, 3> idle;
    idle[0].down = true;  // the level present() wrote into the backend
    latch.observe(idle);
    CHECK(latch.pending());
    latch.present(idle);
    CHECK(!idle[0].down && idle[0].released && !idle[0].pressed);
    CHECK(!latch.pending());
}

static void an_ordinary_click_is_unchanged() {
    ClickLatch latch;
    std::array<LatchedButton, 3> down;
    down[0] = {true, true, false};
    latch.observe(down);
    latch.present(down);
    CHECK(down[0].down && down[0].pressed);
    std::array<LatchedButton, 3> held;
    held[0] = {true, false, false};
    latch.observe(held);
    latch.present(held);
    CHECK(held[0].down && !held[0].pressed && !held[0].released);
    std::array<LatchedButton, 3> up;
    up[0] = {false, false, true};
    latch.observe(up);
    latch.present(up);
    CHECK(!up[0].down && up[0].released);
    CHECK(!latch.pending());
}

static void a_skipped_frame_does_not_eat_the_press() {
    ClickLatch latch;
    std::array<LatchedButton, 3> b;
    b[0] = {false, true, true};
    latch.observe(b);
    // No present(): the frame policy did not render. Later callbacks
    // with no input must leave the whole click queued.
    for (int i = 0; i < 5; ++i) {
        std::array<LatchedButton, 3> idle;
        latch.observe(idle);
    }
    std::array<LatchedButton, 3> frame;
    latch.present(frame);
    CHECK(frame[0].down && frame[0].pressed);
    latch.present(frame);
    CHECK(!frame[0].down && frame[0].released);
}

static void a_second_click_starting_in_the_same_gap_survives() {
    ClickLatch latch;
    std::array<LatchedButton, 3> b;
    b[0] = {true, true, true};  // tap, then the button went down again
    latch.observe(b);
    latch.present(b);
    CHECK(b[0].down && b[0].pressed);
    latch.present(b);
    CHECK(!b[0].down && b[0].released);
    latch.present(b);
    CHECK(b[0].down && b[0].pressed);
    CHECK(!latch.pending());
}

static void buttons_do_not_borrow_each_others_edges() {
    ClickLatch latch;
    std::array<LatchedButton, 3> b;
    b[1] = {false, true, true};  // a right tap; the left button never moved
    latch.observe(b);
    latch.present(b);
    CHECK(!b[0].down && !b[0].pressed);
    CHECK(b[1].down && b[1].pressed);
    latch.present(b);
    CHECK(!b[1].down && b[1].released);
}

static void an_edge_carries_the_point_it_happened_at() {
    ClickLatch latch;
    // A press on a tab and a release across the window, both dispatched
    // after one slow frame. The live pointer is at the release by then, so
    // the press frame has to be handed the tab's point or nothing records
    // a drag candidate.
    latch.observe_edge(0, true, 956.0f, 38.0f);
    latch.observe_edge(0, false, 433.0f, 400.0f);
    std::array<LatchedButton, 3> b;
    latch.hold(b);
    CHECK(!b[0].down);
    const auto press = latch.present(b);
    CHECK(b[0].down && b[0].pressed);
    CHECK(press && press->first == 956.0f && press->second == 38.0f);
    const auto release = latch.present(b);
    CHECK(!b[0].down && b[0].released);
    CHECK(release && release->first == 433.0f && release->second == 400.0f);
    CHECK(!latch.pending());
}

static void a_release_whose_press_a_menu_took_queues_nothing() {
    ClickLatch latch;
    latch.observe_edge(0, false, 100.0f, 100.0f);
    CHECK(!latch.pending());
}

int main() {
    a_tap_between_frames_becomes_a_press_then_a_release();
    an_ordinary_click_is_unchanged();
    a_skipped_frame_does_not_eat_the_press();
    a_second_click_starting_in_the_same_gap_survives();
    buttons_do_not_borrow_each_others_edges();
    an_edge_carries_the_point_it_happened_at();
    a_release_whose_press_a_menu_took_queues_nothing();
    if (failures) {
        std::printf("test_click_latch: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("test_click_latch: PASS\n");
    return 0;
}
