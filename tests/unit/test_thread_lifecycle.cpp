#include <cstdio>

#include "../../src/core/thread_lifecycle.h"

static int failures = 0;
#define CHECK(value)                                                     \
    do {                                                                 \
        if (!(value)) {                                                  \
            std::printf("FAIL: %s line %d\n", #value, __LINE__);         \
            ++failures;                                                  \
        }                                                                \
    } while (0)

using namespace hanabi::lifecycle;

static Facts known(bool pinned = false, bool settled = false,
                   bool snoozed = false, bool archived = false) {
    Facts f;
    f.known = true;
    f.pinned = pinned;
    f.settled = settled;
    f.snoozed = snoozed;
    f.archived = archived;
    return f;
}

static void test_a_verb_only_claims_threads_it_changes() {
    // The undo count has to be the number of threads that moved. A
    // selection where half of it was already settled must not offer to
    // take back settling threads this act never touched, because
    // restoring those would move them twice.
    CHECK(changes(Verb::Settle, known(), std::nullopt, std::nullopt));
    CHECK(!changes(Verb::Settle, known(false, true), std::nullopt, std::nullopt));
    CHECK(!changes(Verb::Settle, known(false, false, false, true),
                   std::nullopt, std::nullopt));
    CHECK(!changes(Verb::Pin, known(true), std::nullopt, std::nullopt));
    CHECK(changes(Verb::Wake, known(false, false, true), std::nullopt, 99));
    CHECK(!changes(Verb::Wake, known(), std::nullopt, std::nullopt));
    CHECK(!changes(Verb::Snooze, known(false, false, true), 99, 99));
    CHECK(changes(Verb::Snooze, known(false, false, true), 100, 99));
    CHECK(!changes(Verb::Archive, Facts{}, std::nullopt, std::nullopt));
}

static void test_a_drop_says_where_the_thread_ends_up() {
    // A settled pin already has its pin, so a flag flip would call a
    // drop on Pinned a no-op and leave it sitting in Settled.
    CHECK(changes(Verb::FilePinned, known(true, true), std::nullopt, std::nullopt));
    CHECK(!changes(Verb::FilePinned, known(true), std::nullopt, std::nullopt));
    CHECK(changes(Verb::FileActive, known(true, true, true, true),
                  std::nullopt, 99));
    CHECK(!changes(Verb::FileActive, known(), std::nullopt, std::nullopt));
    CHECK(drop_verb(Section::Active, Section::Settled) == Verb::FileSettled);
    CHECK(drop_verb(Section::Settled, Section::Pinned) == Verb::FilePinned);
    CHECK(drop_verb(Section::Snoozed, Section::Active) == Verb::Wake);
    CHECK(!drop_verb(Section::Active, Section::Active));
    // Derived and backend-owned sections aren't filing targets.
    CHECK(section_of("needs_you") == Section::None);
    CHECK(section_of("space:123") == Section::None);
    CHECK(section_of("folder:abc") == Section::None);
    CHECK(section_of("status:working") == Section::None);
    CHECK(!drop_verb(Section::Active, Section::Archived));
    CHECK(!drop_verb(Section::Active, Section::Snoozed));
}

static void test_a_range_is_contiguous_parents_either_way() {
    const std::vector<std::string> visual{"a", "b", "", "", "c", "d"};
    CHECK((range_ids(visual, "b", 4) == std::vector<std::string>{"b", "c"}));
    CHECK((range_ids(visual, "c", 0) == std::vector<std::string>{"a", "b", "c"}));
    CHECK((range_ids(visual, "c", 4) == std::vector<std::string>{"c"}));
    // Dragging past either end of the section clamps to it rather than
    // spilling into the next section's rows.
    CHECK((range_ids(visual, "b", 99) == std::vector<std::string>{"b", "c", "d"}));
    CHECK((range_ids(visual, "b", -9) == std::vector<std::string>{"a", "b"}));
    CHECK(range_ids(visual, "gone", 2).empty());
    CHECK(visual_row_at(100.0f, 100.0f, 25.0f, 6) == 0);
    CHECK(visual_row_at(149.0f, 100.0f, 25.0f, 6) == 1);
    CHECK(visual_row_at(9999.0f, 100.0f, 25.0f, 6) == 5);
    CHECK(visual_row_at(-50.0f, 100.0f, 25.0f, 6) == 0);
}

static void test_bands_and_notices() {
    const std::vector<Band> bands{{"pinned", 100, 150}, {"recent", 154, 300}};
    CHECK(band_at(bands, 100)->key == "pinned");
    CHECK(band_at(bands, 152) == nullptr);
    CHECK(band_at(bands, 299)->key == "recent");
    CHECK(band_at(bands, 300) == nullptr);
    CHECK(notice(Verb::Settle, 1) == "Thread settled");
    CHECK(notice(Verb::Archive, 2) == "2 threads archived");
    CHECK(notice(Verb::Pin, 1) == "Thread pinned");
    CHECK(restored_notice(Verb::Pin, 1) == "Thread unpinned");
    CHECK(restored_notice(Verb::Snooze, 3) == "3 threads woken");
    CHECK(act_label(Verb::Settle, 3) == "Settle 3 threads");
    CHECK(kUndoSeconds == 5.0f);
}

static void test_unread_holds_until_new_activity() {
    State s;
    s.unread_held["t"] = 40;
    CHECK(s.holds_unread("t", 40));
    CHECK(s.holds_unread("t", 12));
    CHECK(!s.holds_unread("t", 41));
    CHECK(!s.holds_unread("other", 40));
    s.ask_snooze("a", 123);
    s.ask_snooze("b", std::nullopt);
    CHECK(s.requests.size() == 2);
    CHECK(s.requests[0].verb == Verb::Snooze && s.requests[0].until == 123);
    CHECK(s.requests[1].verb == Verb::Wake);
}

int main() {
    test_a_verb_only_claims_threads_it_changes();
    test_a_drop_says_where_the_thread_ends_up();
    test_a_range_is_contiguous_parents_either_way();
    test_bands_and_notices();
    test_unread_holds_until_new_activity();
    if (failures != 0) std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
