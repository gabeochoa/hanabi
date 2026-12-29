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
    CHECK(sc::classify(true, false, true, false) == sc::Chord::OtherWay);
    CHECK(sc::classify(true, false, false, true) == sc::Chord::SendNow);
    CHECK(sc::classify(true, false, false, false) == sc::Chord::Advance);
    CHECK(sc::classify(false, true, false, false) == sc::Chord::SteerQueued);
    CHECK(sc::classify(false, false, true, false) == sc::Chord::None);
    CHECK(sc::classify(true, false, true, true) == sc::Chord::None);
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

    // Idle, the chords say where you land. While a turn runs, they
    // say when the run reads it, and the queue rows show only while
    // the server actually holds something.
    const auto idle = sc::hint_rows({}, Apply::AfterToolRound);
    CHECK(idle.size() == 3);
    CHECK(idle[1].chord == "Cmd Return" && idle[1].meaning == "Send, next thread");
    CHECK(idle[2].chord == "Cmd Opt Return" && idle[2].meaning == "Send, new thread");
    const auto running = sc::hint_rows({false, true}, Apply::EndOfTurn);
    CHECK(running.size() == 3);
    CHECK(running[0].meaning == "Queue");
    CHECK(running[1].chord == "Cmd Shift Return" && running[1].meaning == "Steer");
    CHECK(running[2].chord == "Cmd Opt Return" && running[2].meaning == "Send now");
    const auto queued = sc::hint_rows({false, true, false, false, true},
                                      Apply::AfterToolRound);
    CHECK(queued.size() == 5);
    CHECK(queued[3].chord == "Ctrl Return" && queued[3].meaning == "Steer queued now");
    CHECK(queued[4].chord == "Opt Up" && queued[4].meaning == "Edit queued");
    // When Command-Return is the send key itself, the card teaches
    // the chord that actually advances.
    const auto cmdSends = sc::hint_rows({false, false, false, true},
                                        Apply::AfterToolRound);
    CHECK(cmdSends[0].chord == "Cmd Return" && cmdSends[0].meaning == "Send");
    CHECK(cmdSends[1].chord == "Cmd Shift Return");

    // The whole destination table, because a chord doing the wrong
    // thing in one place is how send chords lose people.
    using D = sc::Destination;
    const sc::Place draft{true};
    const sc::Place live{false, true};
    const sc::Place editOpen{false, true, true};
    const sc::Place cmdKey{false, false, false, true};
    const sc::Place cmdDraft{true, false, false, true};
    CHECK(sc::destination(sc::Chord::Advance, {}) == D::NextThread);
    CHECK(sc::destination(sc::Chord::SendNow, {}) == D::NewThread);
    CHECK(sc::destination(sc::Chord::OtherWay, {}) == D::Stay);
    CHECK(sc::destination(sc::Chord::Advance, draft) == D::Background);
    CHECK(sc::destination(sc::Chord::SendNow, draft) == D::Background);
    CHECK(sc::destination(sc::Chord::Advance, live) == D::Stay);
    CHECK(sc::destination(sc::Chord::SendNow, live) == D::Stay);
    CHECK(sc::destination(sc::Chord::OtherWay, live) == D::Stay);
    CHECK(sc::destination(sc::Chord::SteerQueued, live) == D::Stay);
    CHECK(sc::destination(sc::Chord::Advance, editOpen) == D::Stay);
    // Command-Return keeps sending when it's the send key, and the
    // advancing meaning moves rather than vanishing.
    CHECK(sc::destination(sc::Chord::Advance, cmdKey) == D::Stay);
    CHECK(sc::destination(sc::Chord::OtherWay, cmdKey) == D::NextThread);
    CHECK(sc::destination(sc::Chord::OtherWay, cmdDraft) == D::Background);
    CHECK(sc::destination(sc::Chord::SendNow, cmdKey) == D::NewThread);

    // Next wraps past the last thread to a new one, and a thread the
    // list doesn't hold has no next at all.
    CHECK(sc::next_thread({"a", "b", "c"}, "b").found &&
          sc::next_thread({"a", "b", "c"}, "b").id == "c");
    CHECK(sc::next_thread({"a", "b", "c"}, "c").found &&
          sc::next_thread({"a", "b", "c"}, "c").id.empty());
    CHECK(!sc::next_thread({"a", "b"}, "child").found);
    CHECK(!sc::next_thread({}, "a").found);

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

    if (failures == 0) { std::printf("OK\n"); return 0; }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
