#include <cstdio>
#include <string>

#include "../../src/ui/composer_queue.h"
#include "../../src/ui/send_chords.h"

namespace sc = hanabi::send_chords;
namespace cq = hanabi::composer_queue;
using api::Apply;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main() {
    std::printf("=== test_send_chords ===\n");
    // Steer doesn't interrupt. That's the whole point of the default.
    CHECK(sc::mode_from_key("") == Apply::AfterToolRound);
    CHECK(sc::boundary(Apply::AfterToolRound, sc::Chord::None, true, true, false) ==
          Apply::AfterToolRound);
    CHECK(sc::classify(true, true, false) == sc::Chord::OtherWay);
    CHECK(sc::classify(true, false, true) == sc::Chord::SendNow);
    CHECK(sc::classify(true, false, false) == sc::Chord::None);
    CHECK(sc::classify(false, true, false) == sc::Chord::None);
    // The flip goes both ways, and from interrupt it stops stopping.
    CHECK(sc::other_way(Apply::AfterToolRound) == Apply::EndOfTurn);
    CHECK(sc::other_way(Apply::EndOfTurn) == Apply::AfterToolRound);
    CHECK(sc::other_way(Apply::Interrupt) == Apply::AfterToolRound);
    CHECK(sc::boundary(Apply::AfterToolRound, sc::Chord::SendNow, true, true, false) ==
          Apply::Interrupt);
    // Idle, chords off, or an edit open: no chord means anything.
    CHECK(sc::boundary(Apply::EndOfTurn, sc::Chord::SendNow, false, true, false) ==
          Apply::EndOfTurn);
    CHECK(sc::boundary(Apply::EndOfTurn, sc::Chord::SendNow, true, false, false) ==
          Apply::EndOfTurn);
    CHECK(sc::boundary(Apply::EndOfTurn, sc::Chord::SendNow, true, true, true) ==
          Apply::EndOfTurn);
    // Interrupt has no account spelling.
    CHECK(std::string(sc::account_word(Apply::Interrupt)).empty());
    CHECK(std::string(sc::account_word(Apply::AfterToolRound)) == "steer");

    const auto idle = sc::hint_rows(false, Apply::AfterToolRound);
    CHECK(idle.size() == 2 && idle[1].meaning == "The other chords work while a turn runs");
    const auto running = sc::hint_rows(true, Apply::EndOfTurn);
    CHECK(running.size() == 3);
    CHECK(running[0].meaning == "Queue");
    CHECK(running[1].chord == "Cmd Shift Return" && running[1].meaning == "Steer");
    CHECK(running[2].chord == "Cmd Opt Return" && running[2].meaning == "Send now");

    // Server rows first, then the held edit, then what's still travelling.
    // Deliver now belongs to the last row the server holds.
    api::QueuedInput a; a.input = 10; a.text = "first"; a.full_text = true;
    api::QueuedInput b; b.input = 12; b.text = std::string(61, 'x'); b.full_text = true;
    api::HeldQueuedEdit held; held.input = 12; held.original = b.text;
    cq::Outgoing out; out.local = 1; out.message.text = "on its way";
    const auto rows = cq::rows({a, b}, {out}, &held);
    CHECK(rows.size() == 3);
    CHECK(rows[0].kind == cq::Kind::Server && rows[1].kind == cq::Kind::Held &&
          rows[2].kind == cq::Kind::Outgoing);
    CHECK(cq::last_deliverable(rows) == 0);
    CHECK(cq::expandable(rows[1]));
    CHECK(cq::rows({}, {cq::Outgoing{2, {}}}, nullptr).empty());  // blank never rows
    // Closing an edit keeps the held record until confirmation, but its
    // replacement is the same message rather than a second queue row.
    out.closes_edit = true;
    const auto closing = cq::rows({a, b}, {out}, &held);
    CHECK(closing.size() == 2);
    CHECK(closing[0].kind == cq::Kind::Server &&
          closing[1].kind == cq::Kind::Outgoing);
    // Confirmation keeps the row up until a snapshot owns it. If another
    // refetch shows the server row first, its input id suppresses the
    // local copy rather than drawing the message twice.
    api::QueuedInput confirmed;
    confirmed.input = 13;
    confirmed.text = out.message.text;
    confirmed.full_text = true;
    out.confirmed_input = 13;
    const auto waiting = cq::rows({a}, {out}, nullptr);
    CHECK(waiting.size() == 2 && waiting[1].kind == cq::Kind::Server &&
          waiting[1].input == 13 && waiting[1].full_text);
    const auto handedOff = cq::rows({a, confirmed}, {out}, nullptr);
    CHECK(handedOff.size() == 2);
    CHECK(handedOff[1].kind == cq::Kind::Server && handedOff[1].input == 13);
    held.input = 13;
    const auto editing = cq::rows({a}, {out}, &held);
    CHECK(editing.size() == 2 && editing[1].kind == cq::Kind::Held);

    // What each card says about itself. A server row names when the
    // run will read it; a message still waiting for a slot here hasn't
    // travelled, and used to borrow the travelling row's word.
    CHECK(cq::delivery_label(rows[0]) == "Steer \xc2\xb7 next tool round");
    api::QueuedInput later; later.input = 20; later.text = "at the end";
    later.apply = Apply::EndOfTurn;
    CHECK(cq::delivery_label(cq::rows({later}, {}, nullptr)[0]) == "End of turn");
    cq::Outgoing steer; steer.local = 3; steer.message.text = "skip those";
    steer.message.steering = true;
    CHECK(cq::delivery_label(cq::rows({}, {steer}, nullptr)[0]) ==
          "Steer \xc2\xb7 Sending\xe2\x80\xa6");
    steer.travelling = false;
    const auto waitingLocal = cq::rows({}, {steer}, nullptr);
    CHECK(waitingLocal[0].kind == cq::Kind::Local);
    CHECK(cq::delivery_label(waitingLocal[0]) == "Steer \xc2\xb7 On this Mac");
    steer.message.steering = false;
    CHECK(cq::delivery_label(cq::rows({}, {steer}, nullptr)[0]) ==
          "Queued on this Mac");
    // Deliver now never lands on a card the server doesn't hold.
    CHECK(cq::last_deliverable(waitingLocal) == -1);

    // The bubble's words, from the same facts.
    using api::SyncState;
    namespace d = hanabi::delivery;
    CHECK(d::bubble_label(SyncState::Persisting, false, Apply::AfterToolRound) ==
          "Sending\xe2\x80\xa6");
    CHECK(d::bubble_label(SyncState::Persisting, true, Apply::AfterToolRound) ==
          "Steer \xc2\xb7 Sending\xe2\x80\xa6");
    CHECK(d::bubble_label(SyncState::Failed, true, Apply::EndOfTurn) ==
          "End of turn \xc2\xb7 Not sent");
    CHECK(d::bubble_label(SyncState::LocalOnly, false, Apply::AfterToolRound) ==
          "On this Mac");
    CHECK(d::bubble_label(SyncState::Synced, true, Apply::AfterToolRound) ==
          "Steer \xc2\xb7 Delivered");
    CHECK(d::bubble_label(SyncState::Synced, false, Apply::AfterToolRound).empty());
    CHECK(d::bubble_label(SyncState::None, true, Apply::AfterToolRound).empty());
    CHECK(d::offers_retry(SyncState::Failed) && d::offers_retry(SyncState::LocalOnly));
    CHECK(!d::offers_retry(SyncState::Persisting) && !d::offers_retry(SyncState::Synced));

    if (failures == 0) { std::printf("OK\n"); return 0; }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
