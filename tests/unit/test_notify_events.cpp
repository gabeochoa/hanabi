// Which state changes are worth a banner (src/util/notify_events.h).
//
// The rule this replaces was a COUNT of blocked threads, and every case below
// that says "the count would not have moved" is a notification the user never
// got. Pure logic — no clock, no AppKit, no session type.
#include <cstdio>
#include <set>
#include <string>

#include "../../src/util/notification_prefs.h"
#include "../../src/util/notify_events.h"
#include "../../src/util/toast_stack.h"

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
    CHECK(transitions(before, blocked, kTitles, Muted{"a"}).empty());
    const auto events = transitions(before, blocked, kTitles);
    CHECK(events.size() == 1);
    if (events.size() == 1) {
        CHECK(events[0].id == "a");
        CHECK(events[0].kind == Event::Kind::Blocked);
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

    // Nothing picks one event any more: all three batch, one banner a kind.
    const auto all = hanabi::notify::banners(transitions(before, now, kTitles));
    CHECK(all.size() == 3);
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

static hanabi::notify::Facts facts_for(const char* title) {
    hanabi::notify::Facts f;
    f.title = title;
    return f;
}

static void test_the_gate_silences_what_it_should() {
    std::printf("test_the_gate_silences_what_it_should\n");
    using namespace hanabi::notify;
    const Snapshot before{{"a", Activity::Running}, {"b", Activity::Running},
                          {"c", Activity::Running}, {"d", Activity::Running},
                          {"e", Activity::Running}, {"f", Activity::Running}};
    FactsById facts;
    facts["a"] = facts_for("hidden"); facts["a"].silent = true;
    facts["b"] = facts_for("on screen"); facts["b"].focused = true;
    facts["c"] = facts_for("muted"); facts["c"].muted = true;
    facts["d"] = facts_for("routine"); facts["d"].routine_automation = true;
    facts["e"] = facts_for("ordinary");
    facts["f"] = facts_for("child"); facts["f"].child = true;
    const Rows blocked{{"a", Activity::Blocked}, {"b", Activity::Blocked},
                       {"c", Activity::Blocked}, {"d", Activity::Blocked},
                       {"e", Activity::Blocked}, {"f", Activity::Blocked}};
    // Hidden blocks too, and stays silent; a routine automation that blocks
    // speaks, because only its finish is quiet.
    auto ev = transitions(before, blocked, facts);
    CHECK(ev.size() == 2);
    CHECK(ev[0].id == "d" && ev[1].id == "e");
    Wants withChildren; withChildren.subagents = true;
    CHECK(transitions(before, blocked, facts, withChildren).size() == 3);
    const Rows finished{{"a", Activity::Finished}, {"b", Activity::Finished},
                        {"c", Activity::Finished}, {"d", Activity::Finished},
                        {"e", Activity::Finished}, {"f", Activity::Finished}};
    ev = transitions(before, finished, facts, withChildren);
    CHECK(ev.size() == 2 && ev[0].id == "e" && ev[1].id == "f");
    // Failed is blocked, and a dropped poll manufactures nothing.
    ev = transitions(before, {{"e", Activity::Failed}}, facts);
    CHECK(ev.size() == 1 && ev[0].kind == Event::Kind::Blocked);
    CHECK(transitions(before, {}, facts).empty());
    // An approval is its own kind under the waiting switch.
    facts["e"].approval = true;
    ev = transitions(before, {{"e", Activity::Waiting}}, facts);
    CHECK(ev.size() == 1 && ev[0].kind == Event::Kind::Approval);
    Wants noWaiting; noWaiting.waiting = false;
    CHECK(transitions(before, {{"e", Activity::Waiting}}, facts, noWaiting).empty());
}

static void test_batches_name_no_sensitive_thread() {
    std::printf("test_batches_name_no_sensitive_thread\n");
    using namespace hanabi::notify;
    Event a{Event::Kind::Blocked, "a", "Alpha"};
    Event b{Event::Kind::Blocked, "b", "Secret plan"};
    b.sensitive = true;
    Event c{Event::Kind::Blocked, "c", "Churn"};
    Event d{Event::Kind::Blocked, "d", "Digest"};
    const auto one = banners({a});
    CHECK(one.size() == 1 && one[0].title == "A run is blocked" &&
          one[0].subtitle == "Alpha" && one[0].category == "session.blocked");
    CHECK(banners({b})[0].subtitle.empty());
    const auto many = banners({a, b, c, d});
    CHECK(many.size() == 1);
    CHECK(many[0].subtitle == "4 chats: Alpha, Churn, +2");
    CHECK(many[0].subtitle.find("Secret") == std::string::npos);
    CHECK(many[0].ids.size() == 4);
    Event child = c; child.id = "kid"; child.child = true;
    const auto split = banners({a, child});
    CHECK(split.size() == 2 && split[1].category == "session.child.blocked");
    // A tap opens the first and up to three behind it, each once.
    const auto route = route_tap({"a", "b", "c", "d", "e", "b"});
    CHECK(route.focus == "a");
    CHECK((route.behind == std::vector<std::string>{"b", "c", "d"}));
    CHECK(reply_target({"a", "b"}) == "a");
    CHECK(route_tap({}).focus.empty());
    // Categories: every kind twice over.
    std::set<std::string> cats;
    for (const auto k : {Event::Kind::Blocked, Event::Kind::Waiting,
                         Event::Kind::Approval, Event::Kind::Finished})
        for (const bool kid : {false, true}) cats.insert(category_of(k, kid));
    CHECK(cats.size() == 8);
}

static void test_a_finish_watch_fires_once() {
    std::printf("test_a_finish_watch_fires_once\n");
    using namespace hanabi::notify;
    FactsById facts; facts["a"] = facts_for("Alpha"); facts["a"].muted = true;
    Wants off; off.finished = false;
    const Snapshot running{{"a", Activity::Running}};
    auto got = gather(running, {{"a", Activity::Other}}, facts, off, {"a"});
    CHECK(got.events.size() == 1 && got.events[0].one_shot);
    CHECK((got.spent_watches == std::vector<std::string>{"a"}));
    // Parking isn't ending, so the watch stays armed.
    got = gather(running, {{"a", Activity::Waiting}}, facts, Wants{}, {"a"});
    CHECK(got.spent_watches.empty());
    // Hidden spends it silently rather than saving it for a later run.
    facts["a"].silent = true;
    got = gather(running, {{"a", Activity::Finished}}, facts, off, {"a"});
    CHECK(got.events.empty() && got.spent_watches.size() == 1);
    // A one-shot never folds into a count.
    Event watched{Event::Kind::Finished, "a", "Alpha"};
    watched.one_shot = true;
    Event plain{Event::Kind::Finished, "b", "Beta"};
    CHECK(banners({watched, plain}).size() == 2);
}

static void test_speech_and_the_badge() {
    std::printf("test_speech_and_the_badge\n");
    using namespace hanabi::notify;
    Event a{Event::Kind::Blocked, "a", "Alpha"};
    SpeechWants w;
    CHECK(!speaks(a, w, Focus::Off));  // the master ships off
    w.master = true;
    CHECK(speaks(a, w, Focus::Off));
    CHECK(speaks(a, w, Focus::Unknowable));  // unknowable isn't a Focus
    CHECK(!speaks(a, w, Focus::On));
    CHECK(!speaks(a, w, Focus::Off, true));
    CHECK(!speaks(a, w, Focus::Off, false, true));
    CHECK(utterance(a) == "A run is blocked. Alpha");
    a.sensitive = true;
    CHECK(utterance(a) == "A run is blocked");
    Event approval{Event::Kind::Approval, "b", "Beta"};
    CHECK(utterance(approval) == "An approval is waiting on you");
    BadgeRow plain; plain.attention = true;
    BadgeRow muted = plain; muted.muted = true;
    BadgeRow hidden = plain; hidden.silent = true;
    BadgeRow sensitive = plain; sensitive.sensitive = true;
    BadgeRow child = plain; child.child = true;
    BadgeRow calm;
    CHECK(badge_count({plain, muted, hidden, sensitive, child, calm}, false) == 1);
    CHECK(badge_count({plain, child}, true, 3) == 5);
    CHECK(menu_bar_chip(2, 1).find("2 working") == 0);
    CHECK(menu_bar_chip(0, 0).empty());
    CHECK(menu_bar_chip(0, 2) == "2 needs you");
}

static void test_quiet_undoes_the_exact_set() {
    std::printf("test_quiet_undoes_the_exact_set\n");
    using namespace hanabi::notification_prefs;
    Preset p;
    p.prefs = Prefs{true, true, false, true, false, true, true};
    const Prefs before = p.prefs;
    p.apply_quiet();
    CHECK(p.is_quiet() && p.can_undo_quiet());
    p.apply_quiet();  // a second press keeps the first snapshot
    CHECK(p.undo_quiet() && p.prefs == before);
    CHECK(!p.can_undo_quiet());
    p.apply_quiet();
    Prefs edited = p.prefs; edited.blocked = true;
    p.hand_edit(edited);
    CHECK(!p.can_undo_quiet() && !p.before_quiet.has_value());
    p.apply_defaults(true);
    CHECK(p.prefs.blocked && p.prefs.finished && !p.prefs.chime);
    p.apply_defaults(false);
    CHECK(!p.prefs.blocked && p.prefs.show);
}


static void test_the_stack_merges_queues_and_keeps_names_private() {
    std::printf("test_the_stack_merges_queues_and_keeps_names_private\n");
    namespace ts = hanabi::toast_stack;
    using Kind = Event::Kind;
    ts::Stack stack;
    // A fleet in one refresh is one card with a count, and the Sensitive
    // thread inside it contributes the number and never its name.
    stack.raise_threads({{Kind::Finished, "a", "Pricing rollout", false, false, false},
                         {Kind::Finished, "b", "Churn query", false, false, false},
                         {Kind::Finished, "c", "Secret plans", false, true, false},
                         {Kind::Blocked, "d", "Nightwatch", false, false, false}});
    CHECK(stack.visible.size() == 2);
    CHECK(stack.visible[0].detail == "3 chats: Pricing rollout, Churn query, +1");
    CHECK(stack.visible[0].detail.find("Secret") == std::string::npos);
    CHECK(!stack.visible[0].mutable_thread());
    CHECK(stack.visible[1].mutable_thread());
    // The next refresh trickling in merges into the standing card, a
    // thread that moved twice still counts once, and the clock starts
    // again for the count that just changed.
    stack.tick(6.0f);
    stack.raise_threads({{Kind::Finished, "e", "Ledger sweep", false, false, false},
                         {Kind::Finished, "a", "Pricing rollout", false, false, false}});
    CHECK(stack.visible.size() == 2);
    CHECK(stack.visible[0].events.size() == 4);
    CHECK(stack.visible[0].seconds_left == ts::kThreadSeconds);
    CHECK(stack.visible[0].detail == "4 chats: Pricing rollout, Churn query, +2");
    // A watched finish stands alone, and an app card refreshed by a newer
    // build takes the new words instead of stacking a duplicate.
    stack.raise_threads({{Kind::Finished, "w", "The one I asked about", false, false, true}});
    stack.raise(ts::app_notice("app:update", "An update is ready", "Restart to use it",
                               ts::Action::RestartUpdate));
    stack.raise(ts::app_notice("app:update", "An update is ready", "A newer build landed",
                               ts::Action::RestartUpdate));
    CHECK(stack.visible.size() == 4);
    CHECK(stack.visible[3].detail == "A newer build landed");
    // Past the ceiling, cards queue with their clocks unstarted. A pointer
    // resting on the stack holds every clock; dismissing promotes the
    // next card with its whole life in front of it.
    stack.raise(ts::app_notice("app:keys", "A shortcut didn't apply", "Cmd+K is taken"));
    CHECK(stack.queued.size() == 1);
    stack.tick(60.0f, /*held=*/true);
    CHECK(stack.visible.size() == 4 && stack.queued.size() == 1);
    stack.dismiss("app:update");
    CHECK(stack.visible.size() == 4 && stack.queued.empty());
    CHECK(stack.visible[3].key == "app:keys");
    CHECK(stack.visible[3].seconds_left == ts::kAppSeconds);
    stack.tick(60.0f);
    CHECK(stack.empty());
    // One Sensitive thread on its own still says something true.
    stack.raise_threads({{Kind::Waiting, "c", "Secret plans", false, true, false}});
    CHECK(stack.visible.size() == 1 && stack.visible[0].detail == "A Sensitive thread");
}

static void test_sounds_coalesce_per_channel() {
    std::printf("test_sounds_coalesce_per_channel\n");
    namespace ts = hanabi::toast_stack;
    ts::SoundGate gate;
    // A fleet finishing over four refreshes is one chime, and the gate can
    // say how many it swallowed. A blocked run in the same window is a
    // different channel, so good news never silences a request -- but its
    // friends blocking with it don't get a second sound either.
    CHECK(gate.admit(ts::SoundChannel::Completion, 100.0));
    CHECK(!gate.admit(ts::SoundChannel::Completion, 101.0));
    CHECK(!gate.admit(ts::SoundChannel::Completion, 104.9));
    CHECK(gate.swallowed(ts::SoundChannel::Completion) == 2);
    CHECK(gate.admit(ts::SoundChannel::InputNeeded, 102.0));
    CHECK(!gate.admit(ts::SoundChannel::InputNeeded, 103.0));
    // The window really ends: news a minute later deserves its own sound.
    CHECK(gate.admit(ts::SoundChannel::Completion, 105.0));
    CHECK(gate.admit(ts::SoundChannel::InputNeeded, 160.0));
    CHECK(ts::channel_of(Event::Kind::Finished) == ts::SoundChannel::Completion);
    CHECK(ts::channel_of(Event::Kind::Approval) == ts::SoundChannel::InputNeeded);
    CHECK(ts::channel_of(Event::Kind::Waiting) == ts::SoundChannel::InputNeeded);
    CHECK(ts::channel_of(Event::Kind::Blocked) == ts::SoundChannel::InputNeeded);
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
    test_the_gate_silences_what_it_should();
    test_batches_name_no_sensitive_thread();
    test_a_finish_watch_fires_once();
    test_speech_and_the_badge();
    test_quiet_undoes_the_exact_set();
    test_the_stack_merges_queues_and_keeps_names_private();
    test_sounds_coalesce_per_channel();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
