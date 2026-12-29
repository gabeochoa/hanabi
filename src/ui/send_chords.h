#pragma once

// What Return does, where a send leaves you, and the chords that act on
// the queue without sending the draft.
//
// The standing mode is the person's, and it defaults to after the tool
// round: steering a run shouldn't stop the work it's in the middle of.
// Hanabi used to send every mid-run message as an interrupt, which is the
// one behavior change here that people will feel, and it's deliberate.
// Interrupt now is still in Settings for anyone who wants the old feel,
// and it stays on this Mac because the account has no spelling for it;
// steer and queue follow the account (api/synced_preferences.h).
//
// Behind the default-off experiment, the chords split by where you
// are. While a turn runs, Command-Shift-Return sends one message the
// other way -- queue from steer, steer from queue, and steer from
// interrupt, since "the other way" from stopping the run is not
// stopping it -- and Command-Option-Return sends it now. In an idle
// thread those two boundaries don't exist, so Command-Return sends and
// opens the next thread in the list's own order, wrapping past the
// last one to a new thread, and Command-Option-Return sends and opens
// a new thread directly. On a new-thread draft either chord starts
// the thread in the background and leaves a fresh draft with the same
// setup, instead of following the create into the thread it made.
// Control-Return never sends the draft at all: it delivers what the
// server already queues, so a half-written follow-up can stay
// half-written while the queued message steers the run now.
//
// One setting moves the table. When Command-Return is itself the send
// key, taking it for "send and move on" would leave the keyboard with
// no ordinary send, so Command-Shift-Return carries that meaning in
// the places where a turn isn't running. The hover card reads the
// same table, so it can't teach a chord the router wouldn't honour.

#include <string>
#include <string_view>
#include <vector>

#include "../api/types.h"

namespace hanabi::send_chords {

using Apply = api::Apply;

enum class Chord { None, Advance, OtherWay, SendNow, SteerQueued };

// Control alone is the queue chord. Control with Shift or Option
// keeps meaning what it always has here, because those spellings
// reached the chords before the harness could hold a real Command.
inline Chord classify(bool cmd, bool ctrl, bool shift, bool option) {
    if (ctrl && !cmd && !shift && !option) return Chord::SteerQueued;
    if (!cmd && !ctrl) return Chord::None;
    if (option && !shift) return Chord::SendNow;
    if (shift && !option) return Chord::OtherWay;
    if (!shift && !option) return Chord::Advance;
    return Chord::None;
}

// The standing mode's Settings spelling, and back. Unknown words read as
// the default rather than as a mode nobody chose.
inline const char* mode_key(Apply a) { return api::apply_wire(a); }
inline Apply mode_from_key(std::string_view key) { return api::apply_from_wire(key); }

// The account's two words. Interrupt has none, so it never travels.
inline const char* account_word(Apply a) {
    if (a == Apply::AfterToolRound) return "steer";
    if (a == Apply::EndOfTurn) return "queue";
    return "";
}
inline bool apply_from_account(std::string_view word, Apply* out) {
    if (word == "steer") { *out = Apply::AfterToolRound; return true; }
    if (word == "queue") { *out = Apply::EndOfTurn; return true; }
    return false;
}

inline Apply other_way(Apply standing) {
    return standing == Apply::AfterToolRound ? Apply::EndOfTurn
                                             : Apply::AfterToolRound;
}

// A boundary only exists while a turn runs and no queued message is
// being edited. Idle, every spelling sends at the standing boundary;
// what the chord changes there is where you land, below.
inline Apply boundary(Apply standing, Chord chord, bool running,
                      bool chords_on, bool editing_queued) {
    if (!running || !chords_on || editing_queued) return standing;
    if (chord == Chord::OtherWay) return other_way(standing);
    if (chord == Chord::SendNow) return Apply::Interrupt;
    return standing;
}

inline const char* boundary_word(Apply a) {
    switch (a) {
        case Apply::AfterToolRound: return "Steer";
        case Apply::EndOfTurn: return "Queue";
        case Apply::Interrupt: return "Send now";
    }
    return "Steer";
}

// Where a send that actually left leaves you. Background is the
// draft's answer: the create runs, and the composer stays for the
// next one rather than opening the thread that was just made.
enum class Destination { Stay, NextThread, NewThread, Background };

// The facts the table reads, and nothing else. The router fills these
// in from live state at the moment Return lands.
struct Place {
    bool draft = false;            // a new-thread composer, no thread yet
    bool running = false;          // a turn is running in this thread
    bool editing_queued = false;   // Return puts an edit back on the queue
    bool cmd_return_sends = false; // Command-Return is the send key itself
    bool queued = false;           // the server holds something steerable
};

inline Destination destination(Chord chord, Place place) {
    if (place.editing_queued) return Destination::Stay;
    switch (chord) {
        case Chord::Advance:
            // Command-Return can't advance when it's the only send.
            if (place.cmd_return_sends || place.running) return Destination::Stay;
            return place.draft ? Destination::Background : Destination::NextThread;
        case Chord::SendNow:
            if (place.running) return Destination::Stay;  // send now, here
            return place.draft ? Destination::Background : Destination::NewThread;
        case Chord::OtherWay:
            // The flip while a turn runs; the advancing send in the
            // places Command-Return can't be, when it is the send key.
            if (!place.cmd_return_sends || place.running) return Destination::Stay;
            return place.draft ? Destination::Background : Destination::NextThread;
        case Chord::None:
        case Chord::SteerQueued:
            return Destination::Stay;
    }
    return Destination::Stay;
}

// The named actions a keybinding rule can reach, which is the same
// table without the chord: a rule may put "send and go to the next
// thread" on a key this file never heard of.
enum class Action { Background, NewThread, NextThread, SteerQueued, EditQueued };

// What follows `here` in the list's own order. An empty id with
// `found` set means here was last, which wraps to a new thread; a
// thread the list doesn't hold -- a child, an archived thread opened
// by link -- has no next, so the send stays where it is rather than
// guessing a destination.
struct Next {
    bool found = false;
    std::string id;
};
inline Next next_thread(const std::vector<std::string>& order,
                        const std::string& here) {
    for (std::size_t i = 0; i < order.size(); ++i)
        if (order[i] == here)
            return {true, i + 1 < order.size() ? order[i + 1] : std::string()};
    return {};
}

struct HintRow {
    std::string chord;
    std::string meaning;
};

// The hover card names what each chord does HERE, in the order a
// reader meets them. A queue row appears only while the server holds
// something to steer, because a chord that would do nothing isn't a
// thing to teach.
inline std::vector<HintRow> hint_rows(Place place, Apply standing) {
    const std::string advance =
        place.cmd_return_sends ? "Cmd Shift Return" : "Cmd Return";
    const std::string plain = place.cmd_return_sends ? "Cmd Return" : "Return";
    std::vector<HintRow> rows;
    if (place.draft) {
        rows = {{plain, "Start"},
                {advance, "Start in background"}};
    } else if (place.running) {
        rows = {{plain, boundary_word(standing)},
                {"Cmd Shift Return", boundary_word(other_way(standing))},
                {"Cmd Opt Return", "Send now"}};
    } else {
        rows = {{plain, "Send"},
                {advance, "Send, next thread"},
                {"Cmd Opt Return", "Send, new thread"}};
    }
    if (place.queued && !place.draft)
        rows.push_back({"Ctrl Return", "Steer queued now"});
    if (place.queued && !place.draft)
        rows.push_back({"Opt Up", "Edit queued"});
    return rows;
}

}  // namespace hanabi::send_chords
