// The rail's mark grouping (src/ui/minimap_marks.h).
//
// WHY THIS IS A UNIT TEST AND NOT A SCRIPT. The property is "the rail never
// draws more marks than it has pixels for", and the only way a script could
// observe it is by counting entities on a thread long enough to trigger it —
// which needs a 3,000-message fixture, a census and a threshold, i.e. a gate.
// The gate exists (scripts/events_gate.sh) and measures the app. This pins the
// arithmetic underneath it, which is where the two ways it can be wrong live:
// grouping when it should not (every existing rail changes, and
// tests/ui/minimap_navigator.e2e goes red), and mis-summing the heights (every
// mark below a group points at the wrong message and nothing says so).
//
// Written against the ungrouped code, which is the defect it exists to catch.
// The injection is one line — the guard forced true, so `group_marks` always
// returns one slot per item, which is exactly what the transcript did before
// this branch:
//
//     test_a_crowded_rail_is_bounded
//       FAIL: out.size() <= static_cast<size_t>(kRailH / mm::kMinDotH) + 2 (line 98)
//       FAIL: out.size() < h.size() (line 99)
//       FAIL: mm::slot_h(out[i].height, total, kRailH) >= mm::kMinDotH (line 102)   [x1999]
//     2001 failed
//
// 2,000 items on a 700px rail came back as 2,000 marks, which is 4,000px of
// 2px dots stacked into 700px of rail, and 1,999 of them cannot draw the dot
// their slot is supposed to hold.
//
// SAY WHICH ROWS DID *NOT* GO RED, because "the test failed" is only evidence
// once you know where. `test_a_group_keeps_the_most_worth_seeing_kind` passed
// under the injection and is right to: with one slot per item, slot 0 IS item
// 0, and item 0 is the Ask. That row guards the priority rule, not the
// bounding, and it goes red on its own defect (swap two arms of
// `mark_priority`). The three "nothing changed" rows passed too, which is the
// whole point of them — they assert the behaviour the injection restores.

#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "../../src/ui/minimap_marks.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

namespace mm = hanabi::minimap;

static bool near(float a, float b) { return std::fabs(a - b) < 0.05f; }

static constexpr float kRailH = 700.0f;

// n items of equal height, all Note.
static void uniform(size_t n, float h, std::vector<float>& heights,
                    std::vector<mm::Mark>& marks) {
    heights.assign(n, h);
    marks.assign(n, mm::Mark::Note);
}

// A thread the rail can show one mark per item of. THE IMPORTANT ONE: this is
// every thread anybody has today, and the answer has to be "nothing changed".
static void test_a_rail_with_room_keeps_one_mark_per_item() {
    std::printf("test_a_rail_with_room_keeps_one_mark_per_item\n");
    std::vector<float> h;
    std::vector<mm::Mark> m;
    // 120 items, 240px of dots on a 700px rail — the shape of
    // tests/ui/minimap_navigator.e2e's 160-message fixture.
    uniform(120, 90.0f, h, m);
    const auto out = mm::group_marks(h, m, 0.0f, 120 * 90.0f, kRailH);
    CHECK(out.size() == 120);
    // Each group is exactly its item, at its own top, in order.
    for (size_t i = 0; i < out.size(); ++i) {
        CHECK(out[i].firstItem == static_cast<int>(i));
        CHECK(near(out[i].height, 90.0f));
        CHECK(near(out[i].topY, static_cast<float>(i) * 90.0f));
    }
}

// A SHORT item in a sparse thread keeps its own mark too, sub-2px slot and
// all. The guard is on the rail's total occupancy, not on each item, and this
// is the case that distinguishes the two: per-item thresholding would merge
// the 4px row into its neighbour and change a rail that works.
static void test_a_short_row_in_a_sparse_thread_keeps_its_mark() {
    std::printf("test_a_short_row_in_a_sparse_thread_keeps_its_mark\n");
    std::vector<float> h(60, 200.0f);
    std::vector<mm::Mark> m(60, mm::Mark::Reply);
    h[30] = 4.0f;  // a date divider between two long answers
    const float total = 59 * 200.0f + 4.0f;
    const auto out = mm::group_marks(h, m, 0.0f, total, kRailH);
    CHECK(out.size() == 60);
    CHECK(out[30].firstItem == 30);
    // And its slot really is under a dot high, which is the thing that is
    // being deliberately tolerated.
    CHECK(mm::slot_h(out[30].height, total, kRailH) < mm::kMinDotH);
}

// The thread that started this: more items than the rail has pixels.
static void test_a_crowded_rail_is_bounded() {
    std::printf("test_a_crowded_rail_is_bounded\n");
    std::vector<float> h;
    std::vector<mm::Mark> m;
    uniform(2000, 60.0f, h, m);
    const float total = 2000 * 60.0f;
    const auto out = mm::group_marks(h, m, 0.0f, total, kRailH);
    CHECK(out.size() <= static_cast<size_t>(kRailH / mm::kMinDotH) + 2);
    CHECK(out.size() < h.size());
    // Every group earns a drawable dot, except possibly the tail.
    for (size_t i = 0; i + 1 < out.size(); ++i)
        CHECK(mm::slot_h(out[i].height, total, kRailH) >= mm::kMinDotH);
}

// POSITION IS THE WHOLE POINT. A group's height is the sum of its items', so
// the slots still tile the rail exactly and no mark below a group drifts.
static void test_grouping_preserves_the_rail_s_arithmetic() {
    std::printf("test_grouping_preserves_the_rail_s_arithmetic\n");
    std::vector<float> h;
    std::vector<mm::Mark> m;
    uniform(2000, 60.0f, h, m);
    const float total = 2000 * 60.0f;
    const auto out = mm::group_marks(h, m, 0.0f, total, kRailH);
    float sum = 0.0f;
    for (const auto& s : out) {
        // Each group starts where the previous one ended.
        CHECK(near(s.topY, sum));
        sum += s.height;
    }
    CHECK(near(sum, total));
    // And the first group still starts at the content offset it was given,
    // which is NOT zero in the app: the sub-agent rollup sits above item 0.
    const auto lead = mm::group_marks(h, m, 137.0f, total, kRailH);
    CHECK(near(lead[0].topY, 137.0f));
}

// A group wears the rarest thing in it. Forty tool rows and one question
// collapsed together is still, to a reader scanning for their own words, a
// question.
static void test_a_group_keeps_the_most_worth_seeing_kind() {
    std::printf("test_a_group_keeps_the_most_worth_seeing_kind\n");
    std::vector<float> h(2000, 60.0f);
    std::vector<mm::Mark> m(2000, mm::Mark::Machinery);
    m[0] = mm::Mark::Ask;
    m[1] = mm::Mark::Note;
    const auto out = mm::group_marks(h, m, 0.0f, 2000 * 60.0f, kRailH);
    CHECK(out.size() > 1);
    CHECK(out[0].firstItem == 0);
    CHECK(out[0].mark == mm::Mark::Ask);
    // Ask beats Notice beats Reply beats Machinery beats Note, and the order
    // is what the group-wearing above depends on.
    CHECK(mm::mark_priority(mm::Mark::Ask) <
          mm::mark_priority(mm::Mark::Notice));
    CHECK(mm::mark_priority(mm::Mark::Starred) < mm::mark_priority(mm::Mark::Ask));
    CHECK(mm::kAllMarks.size() == 6 && mm::kAllMarks[0] == mm::Mark::Starred);
    CHECK(mm::mark_key(mm::Mark::Starred) == "starred");
    CHECK(!mm::mark_hidden("", mm::Mark::Starred));
    CHECK(mm::mark_hidden(mm::toggle_mark("", mm::Mark::Starred), mm::Mark::Starred));
    CHECK(mm::mark_priority(mm::Mark::Notice) <
          mm::mark_priority(mm::Mark::Reply));
    CHECK(mm::mark_priority(mm::Mark::Reply) <
          mm::mark_priority(mm::Mark::Machinery));
    CHECK(mm::mark_priority(mm::Mark::Machinery) <
          mm::mark_priority(mm::Mark::Note));
}

// The tail of a crowded thread is the end of the conversation, which is where
// a reader aims most often. It gets a short slot rather than being dropped.
static void test_the_tail_is_not_dropped() {
    std::printf("test_the_tail_is_not_dropped\n");
    std::vector<float> h(1001, 60.0f);
    std::vector<mm::Mark> m(1001, mm::Mark::Note);
    const auto out = mm::group_marks(h, m, 0.0f, 1001 * 60.0f, kRailH);
    CHECK(!out.empty());
    // The last group's last item is the last item there is: nothing after the
    // final group has been silently discarded.
    float sum = 0.0f;
    for (const auto& s : out) sum += s.height;
    CHECK(near(sum, 1001 * 60.0f));
}

// Degenerate inputs answer with nothing rather than dividing by zero.
static void test_nothing_to_map() {
    std::printf("test_nothing_to_map\n");
    std::vector<float> h;
    std::vector<mm::Mark> m;
    CHECK(mm::group_marks(h, m, 0.0f, 0.0f, kRailH).empty());
    uniform(10, 60.0f, h, m);
    CHECK(mm::group_marks(h, m, 0.0f, 0.0f, kRailH).empty());
    CHECK(mm::group_marks(h, m, 0.0f, 600.0f, 0.0f).empty());
}

static void test_the_mark_filter_hides_exactly_what_it_names() {
    using hanabi::minimap::Mark;
    // No filter is the shipped behaviour: everything shows.
    for (const auto mark : hanabi::minimap::kAllMarks)
        CHECK(!hanabi::minimap::mark_hidden("", mark));

    const std::string one = hanabi::minimap::toggle_mark("", Mark::Reply);
    CHECK(hanabi::minimap::mark_hidden(one, Mark::Reply));
    CHECK(!hanabi::minimap::mark_hidden(one, Mark::Ask));
    CHECK(!hanabi::minimap::mark_hidden(one, Mark::Machinery));

    // Toggling the same kind restores it, and leaves the others alone.
    const std::string two = hanabi::minimap::toggle_mark(one, Mark::Ask);
    CHECK(hanabi::minimap::mark_hidden(two, Mark::Reply));
    CHECK(hanabi::minimap::mark_hidden(two, Mark::Ask));
    const std::string back = hanabi::minimap::toggle_mark(two, Mark::Reply);
    CHECK(!hanabi::minimap::mark_hidden(back, Mark::Reply));
    CHECK(hanabi::minimap::mark_hidden(back, Mark::Ask));

    // Every kind can be hidden and restored, one at a time.
    for (const auto mark : hanabi::minimap::kAllMarks) {
        const std::string hidden = hanabi::minimap::toggle_mark("", mark);
        CHECK(hanabi::minimap::mark_hidden(hidden, mark));
        for (const auto other : hanabi::minimap::kAllMarks)
            if (other != mark) CHECK(!hanabi::minimap::mark_hidden(hidden, other));
        CHECK(hanabi::minimap::toggle_mark(hidden, mark).empty());
    }

    // A key that is a prefix of another must not match it.
    CHECK(!hanabi::minimap::mark_hidden("notice", Mark::Note));
    CHECK(hanabi::minimap::mark_hidden("notice", Mark::Notice));
    CHECK(hanabi::minimap::mark_hidden("note", Mark::Note));
    CHECK(!hanabi::minimap::mark_hidden("note", Mark::Notice));

    // Every kind has its own key.
    std::set<std::string_view> keys;
    for (const auto mark : hanabi::minimap::kAllMarks)
        CHECK(keys.insert(hanabi::minimap::mark_key(mark)).second);
    CHECK(keys.size() == hanabi::minimap::kAllMarks.size());
}

// One predicate, and a rail that stays off the scrollbar and inside its
// pane. The band used to reserve the lane at sixty messages while the rail
// showed on content alone, the strip overlapped the bar by 2pt, and the
// marks' hit target ran 3pt past the pane's right edge.
static void test_the_rail_shows_by_one_rule_and_clears_the_scrollbar() {
    std::printf("test_the_rail_shows_by_one_rule_and_clears_the_scrollbar\n");
    // Content past the viewport is the whole content rule, whatever the
    // message count was: a short cell's short thread earns its rail, and a
    // long thread that fits doesn't keep one.
    CHECK(mm::rail_shown(400.0f, 1000.0f, 300.0f));
    CHECK(!mm::rail_shown(400.0f, 340.0f, 300.0f));
    CHECK(!mm::rail_shown(400.0f, 1000.0f, 51.0f));
    // The width floor is where a 16pt gutter and a 120pt column stop
    // clearing the rail.
    CHECK(mm::rail_shown(mm::kMinRailPaneW, 1000.0f, 300.0f));
    CHECK(!mm::rail_shown(mm::kMinRailPaneW - 1.0f, 1000.0f, 300.0f));
    CHECK(16.0f + 120.0f <= mm::rail_x(mm::kMinRailPaneW));

    for (float paneW : {156.0f, 250.0f, 804.0f}) {
        const float x = mm::rail_x(paneW);
        CHECK(x + mm::kRailW <= paneW - mm::kScrollbarW);  // no ticks on the bar
        const float hitW = 28.0f;
        const float hitX = x + mm::mark_hit_offset(hitW);
        CHECK(hitX + hitW == paneW - mm::kScrollbarW);
        CHECK(hitX < x);  // the extra target is on the reading side
    }
}

int main() {
    std::printf("=== minimap mark grouping ===\n");
    test_a_rail_with_room_keeps_one_mark_per_item();
    test_a_short_row_in_a_sparse_thread_keeps_its_mark();
    test_a_crowded_rail_is_bounded();
    test_grouping_preserves_the_rail_s_arithmetic();
    test_a_group_keeps_the_most_worth_seeing_kind();
    test_the_tail_is_not_dropped();
    test_nothing_to_map();
    test_the_mark_filter_hides_exactly_what_it_names();
    test_the_rail_shows_by_one_rule_and_clears_the_scrollbar();
    if (g_failures == 0) {
        std::printf("all passed\n");
        return 0;
    }
    std::printf("%d failed\n", g_failures);
    return 1;
}
