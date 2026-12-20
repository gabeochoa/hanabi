// Which state changes are worth a banner (src/util/notify_events.h).
//
// The rule this replaces was a COUNT of blocked threads, and every case below
// that says "the count would not have moved" is a notification the user never
// got. Pure logic — no clock, no AppKit, no session type.
#include <cstdio>
#include <set>
#include <string>

#include "../../src/util/notify_events.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

using hanabi::notify::Activity;
using hanabi::notify::advance_snapshot;
using hanabi::notify::Event;
using hanabi::notify::snapshot;
using hanabi::notify::Snapshot;
using hanabi::notify::transitions;
using hanabi::notify::Wants;

using Row = std::pair<std::string, Activity>;
using Rows = std::vector<Row>;
using Titles = std::map<std::string, std::string>;
using Muted = std::set<std::string>;

static const Titles kTitles = {{"a", "Pricing rollout"},
                               {"b", "Churn query"},
                               {"c", "Nightwatch"}};

static void test_first_sight_is_never_news() {
    std::printf("test_first_sight_is_never_news\n");
    // Launching into an inbox where everything is already blocked must be
    // silent, however many there are.
    const Rows cur = {{"a", Activity::Blocked}, {"b", Activity::Blocked}};
    CHECK(transitions({}, cur, kTitles).empty());
}

static void test_a_thread_that_blocks_is_reported_by_name() {
    std::printf("test_a_thread_that_blocks_is_reported_by_name\n");
    const auto before = snapshot({{"a", Activity::Other}});
    const auto ev = transitions(before, {{"a", Activity::Blocked}}, kTitles);
    CHECK(ev.size() == 1);
    if (ev.size() == 1) {
        CHECK(ev[0].kind == Event::Kind::Blocked);
        CHECK(ev[0].id == "a");
        CHECK(ev[0].title == "Pricing rollout");
    }
}

static void test_a_swap_still_notifies() {
    std::printf("test_a_swap_still_notifies\n");
    // THE case the count rule missed: one thread unblocks in the same refresh
    // as another blocks. Two blocked before, two blocked after.
    const auto before =
        snapshot({{"a", Activity::Blocked}, {"b", Activity::Blocked},
                  {"c", Activity::Other}});
    const auto ev = transitions(
        before,
        {{"a", Activity::Blocked}, {"b", Activity::Other}, {"c", Activity::Blocked}},
        kTitles);
    CHECK(ev.size() == 1);
    if (ev.size() == 1) {
        CHECK(ev[0].kind == Event::Kind::Blocked);
        CHECK(ev[0].id == "c");
    }
}

static void test_finishing_is_its_own_kind() {
    std::printf("test_finishing_is_its_own_kind\n");
    const auto before = snapshot({{"c", Activity::Other}});
    const auto ev = transitions(before, {{"c", Activity::Finished}}, kTitles);
    CHECK(ev.size() == 1);
    if (ev.size() == 1) CHECK(ev[0].kind == Event::Kind::Finished);
}

static void test_standing_still_says_nothing() {
    std::printf("test_standing_still_says_nothing\n");
    const auto before =
        snapshot({{"a", Activity::Blocked}, {"c", Activity::Finished}});
    CHECK(transitions(before,
                      {{"a", Activity::Blocked}, {"c", Activity::Finished}},
                      kTitles)
              .empty());
    // Going quiet is not news either.
    CHECK(transitions(before,
                      {{"a", Activity::Other}, {"c", Activity::Other}},
                      kTitles)
              .empty());
}

static void test_a_vanished_thread_is_not_an_event() {
    std::printf("test_a_vanished_thread_is_not_an_event\n");
    const auto before = snapshot({{"a", Activity::Blocked}});
    CHECK(transitions(before, {}, kTitles).empty());
}

static void test_a_missing_title_is_empty_not_a_crash() {
    std::printf("test_a_missing_title_is_empty_not_a_crash\n");
    const auto before = snapshot({{"zz", Activity::Other}});
    const auto ev = transitions(before, {{"zz", Activity::Blocked}}, kTitles);
    CHECK(ev.size() == 1);
    if (ev.size() == 1) CHECK(ev[0].title.empty());
}

static void test_a_muted_thread_says_nothing() {
    std::printf("test_a_muted_thread_says_nothing\n");
    const auto before =
        snapshot({{"a", Activity::Other}, {"b", Activity::Other}});
    const Rows cur = {{"a", Activity::Blocked}, {"b", Activity::Blocked}};

    // Unmuted, this is two banners.
    CHECK(transitions(before, cur, kTitles).size() == 2);

    // Muting one silences that one and only that one — muting a thread is not
    // a do-not-disturb switch for the whole app.
    const auto ev = transitions(before, cur, kTitles, Muted{"a"});
    CHECK(ev.size() == 1);
    if (ev.size() == 1) CHECK(ev[0].id == "b");

    CHECK(transitions(before, cur, kTitles, Muted{"a", "b"}).empty());
}

static void test_unmuting_does_not_replay_what_was_missed() {
    std::printf("test_unmuting_does_not_replay_what_was_missed\n");
    // A thread blocks while muted: silent, but the caller still records it.
    const auto before = snapshot({{"a", Activity::Other}});
    const Rows blockedNow = {{"a", Activity::Blocked}};
    CHECK(transitions(before, blockedNow, kTitles, Muted{"a"}).empty());

    // Unmute on the next refresh, with the thread still blocked. Nothing has
    // changed since the snapshot, so there is nothing to announce — the banner
    // would be about something that happened while the user asked for quiet.
    const auto after = snapshot(blockedNow);
    CHECK(transitions(after, blockedNow, kTitles).empty());
}

static void test_muting_an_unknown_thread_is_harmless() {
    std::printf("test_muting_an_unknown_thread_is_harmless\n");
    // The mute set outlives the threads in it (it is persisted by id), so it
    // routinely names threads this refresh has never heard of.
    const auto before = snapshot({{"a", Activity::Other}});
    const auto ev =
        transitions(before, {{"a", Activity::Blocked}}, kTitles, Muted{"gone"});
    CHECK(ev.size() == 1);
}

static void test_native_delivery_is_suppressed_for_muted_threads() {
    std::printf("test_native_delivery_is_suppressed_for_muted_threads\n");
    const auto before = snapshot({{"a", Activity::Other}});
    const Rows blocked = {{"a", Activity::Blocked}};
    CHECK(!hanabi::notify::native_event(before, blocked, kTitles, Muted{"a"})
               .has_value());
    const auto event = hanabi::notify::native_event(before, blocked, kTitles);
    CHECK(event.has_value());
    if (event.has_value()) {
        CHECK(event->id == "a");
        CHECK(event->kind == Event::Kind::Blocked);
    }
}

static void test_a_subagent_is_silent_until_the_reader_asks() {
    hanabi::notify::Snapshot prev{{"parent", hanabi::notify::Activity::Other},
                                  {"child", hanabi::notify::Activity::Other}};
    const std::vector<std::pair<std::string, hanabi::notify::Activity>> now{
        {"parent", hanabi::notify::Activity::Other},
        {"child", hanabi::notify::Activity::Blocked}};
    const std::map<std::string, std::string> titles{{"child", "a child"}};
    hanabi::notify::Children children{"child"};

    hanabi::notify::Wants off;
    off.subagents = false;
    CHECK(hanabi::notify::transitions(prev, now, titles, {}, children, off)
              .empty());
    CHECK(!hanabi::notify::native_event(prev, now, titles, {}, children, off)
               .has_value());

    hanabi::notify::Wants on;
    on.subagents = true;
    const auto reported =
        hanabi::notify::transitions(prev, now, titles, {}, children, on);
    CHECK(reported.size() == 1);
    if (!reported.empty()) CHECK(reported[0].id == "child");

    // A thread that is nobody's child is unaffected either way.
    const std::vector<std::pair<std::string, hanabi::notify::Activity>> top{
        {"parent", hanabi::notify::Activity::Blocked}};
    CHECK(hanabi::notify::transitions(prev, top, titles, {}, children, off)
              .size() == 1);
}

static void test_a_muted_subagent_stays_muted_when_asked_for() {
    hanabi::notify::Snapshot prev{{"child", hanabi::notify::Activity::Other}};
    const std::vector<std::pair<std::string, hanabi::notify::Activity>> now{
        {"child", hanabi::notify::Activity::Blocked}};
    hanabi::notify::Wants on;
    on.subagents = true;
    CHECK(hanabi::notify::transitions(prev, now, {}, {"child"},
                                      {"child"}, on)
              .empty());
}

static void test_the_chime_is_not_under_the_master() {
    const hanabi::notify::Event finished{
        hanabi::notify::Event::Kind::Finished, "t", "t"};
    const hanabi::notify::Event blocked{hanabi::notify::Event::Kind::Blocked,
                                        "t", "t"};

    CHECK(hanabi::notify::cue_for(finished, true).chime);
    CHECK(!hanabi::notify::cue_for(finished, false).chime);
    // Blocked is not a finished run, so it is not this cue.
    CHECK(!hanabi::notify::cue_for(blocked, true).chime);
    // No event, no cue.
    CHECK(!hanabi::notify::cue_for(std::nullopt, true).chime);
    // The cue has its own event: a finished run beside a blocked one still
    // chimes, and the banner switches do not get a vote.
    const Snapshot before{{"a", Activity::Other}, {"b", Activity::Other}};
    const auto cue = hanabi::notify::finished_event(
        before, {{"a", Activity::Finished}, {"b", Activity::Blocked}}, kTitles);
    CHECK(cue && cue->id == "a");
}

static void test_an_automation_finishing_is_quiet_but_blocking_is_not() {
    const Snapshot before{{"auto", Activity::Other}, {"person", Activity::Other}};
    const std::set<std::string> automations{"auto"};
    auto ev = transitions(before, {{"auto", Activity::Finished}, {"person", Activity::Other}}, kTitles,
                          {}, {}, Wants{}, automations);
    CHECK(ev.empty());
    ev = transitions(before, {{"auto", Activity::Blocked}, {"person", Activity::Other}}, kTitles, {},
                     {}, Wants{}, automations);
    CHECK(ev.size() == 1 && ev[0].kind == Event::Kind::Blocked);
    ev = transitions(before, {{"auto", Activity::Other}, {"person", Activity::Finished}}, kTitles, {},
                     {}, Wants{}, automations);
    CHECK(ev.size() == 1 && ev[0].id == "person");
}

static void test_each_kind_has_its_own_switch() {
    const Snapshot before{{"a", Activity::Other}, {"b", Activity::Other}, {"c", Activity::Other}};
    const std::vector<std::pair<std::string, Activity>> now{
        {"a", Activity::Finished}, {"b", Activity::Blocked}, {"c", Activity::Waiting}};
    auto ev = transitions(before, now, kTitles);
    CHECK(ev.size() == 3);
    Wants w;
    w.finished = false;
    ev = transitions(before, now, kTitles, {}, {}, w);
    CHECK(ev.size() == 2);
    for (const auto& e : ev) CHECK(e.kind != Event::Kind::Finished);
    w = Wants{};
    w.blocked = false;
    ev = transitions(before, now, kTitles, {}, {}, w);
    CHECK(ev.size() == 2);
    for (const auto& e : ev) CHECK(e.kind != Event::Kind::Blocked);
    w = Wants{};
    w.waiting = false;
    ev = transitions(before, now, kTitles, {}, {}, w);
    CHECK(ev.size() == 2);
    for (const auto& e : ev) CHECK(e.kind != Event::Kind::Waiting);
    w.finished = false;
    w.blocked = false;
    CHECK(transitions(before, now, kTitles, {}, {}, w).empty());

    const auto pick = native_event(before, now, kTitles);
    CHECK(pick && pick->kind == Event::Kind::Blocked && pick->id == "b");
    Wants noBlocked;
    noBlocked.blocked = false;
    const auto next = native_event(before, now, kTitles, {}, {}, noBlocked);
    CHECK(next && next->kind == Event::Kind::Waiting && next->id == "c");
    Wants onlyFinished;
    onlyFinished.blocked = false;
    onlyFinished.waiting = false;
    const auto last = native_event(before, now, kTitles, {}, {}, onlyFinished);
    CHECK(last && last->kind == Event::Kind::Finished && last->id == "a");
    CHECK(cue_for(last, true).chime);
    CHECK(!cue_for(next, true).chime);
}

void test_advancing_a_snapshot_matches_remaking_it() {
    Snapshot seen = snapshot({{"a", Activity::Other}, {"b", Activity::Other},
                              {"gone", Activity::Blocked}});
    const std::vector<std::pair<std::string, Activity>> moved = {
        {"a", Activity::Blocked}, {"b", Activity::Other}, {"gone", Activity::Blocked}};
    advance_snapshot(seen, moved);
    CHECK(seen == snapshot(moved));
    // A new thread joins without a rebuild being observable.
    const std::vector<std::pair<std::string, Activity>> joined = {
        {"a", Activity::Blocked}, {"b", Activity::Other},
        {"gone", Activity::Blocked}, {"c", Activity::Finished}};
    advance_snapshot(seen, joined);
    CHECK(seen == snapshot(joined));
    // One leaves: it must drop out, or its return would read as a transition
    // instead of a first sighting.
    const std::vector<std::pair<std::string, Activity>> shrank = {
        {"a", Activity::Blocked}, {"b", Activity::Other}, {"c", Activity::Finished}};
    advance_snapshot(seen, shrank);
    CHECK(seen == snapshot(shrank));
    CHECK(transitions(seen, {{"a", Activity::Blocked}, {"b", Activity::Other},
                             {"c", Activity::Finished}, {"gone", Activity::Blocked}},
                      {{"gone", "back again"}}).empty());
}

int main() {
    test_each_kind_has_its_own_switch();
    test_an_automation_finishing_is_quiet_but_blocking_is_not();
    std::printf("=== test_notify_events ===\n");
    test_first_sight_is_never_news();
    test_a_thread_that_blocks_is_reported_by_name();
    test_a_swap_still_notifies();
    test_finishing_is_its_own_kind();
    test_standing_still_says_nothing();
    test_a_vanished_thread_is_not_an_event();
    test_a_missing_title_is_empty_not_a_crash();
    test_a_muted_thread_says_nothing();
    test_unmuting_does_not_replay_what_was_missed();
    test_muting_an_unknown_thread_is_harmless();
    test_native_delivery_is_suppressed_for_muted_threads();
    test_a_subagent_is_silent_until_the_reader_asks();
    test_a_muted_subagent_stays_muted_when_asked_for();
    test_the_chime_is_not_under_the_master();
    test_advancing_a_snapshot_matches_remaking_it();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
