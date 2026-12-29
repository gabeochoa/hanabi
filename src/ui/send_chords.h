#pragma once

// What Return does while a turn is running, and the two chords that send
// one message another way.
//
// The standing mode is the person's, and it defaults to after the tool
// round: steering a run shouldn't stop the work it's in the middle of.
// Hanabi used to send every mid-run message as an interrupt, which is the
// one behavior change here that people will feel, and it's deliberate.
// Interrupt now is still in Settings for anyone who wants the old feel,
// and it stays on this Mac because the account has no spelling for it;
// steer and queue follow the account (api/synced_preferences.h).
//
// Behind the default-off experiment, Command-Shift-Return sends one
// message the other way -- queue from steer, steer from queue, and steer
// from interrupt, since "the other way" from stopping the run is not
// stopping it. Command-Option-Return sends it now, or delivers the queue
// when nothing is typed. Hanabi's old single chord queued on
// Command-Option, the opposite meaning; the reference's table wins,
// because matching it is the point and the chords are off by default in
// both apps.

#include <string>
#include <string_view>
#include <vector>

#include "../api/types.h"

namespace hanabi::send_chords {

using Apply = api::Apply;

enum class Chord { None, OtherWay, SendNow };

inline Chord classify(bool cmd, bool shift, bool option) {
    if (!cmd) return Chord::None;
    if (option && !shift) return Chord::SendNow;
    if (shift && !option) return Chord::OtherWay;
    return Chord::None;
}

// The standing mode's Settings spelling, and back. Unknown words read as
// the default rather than as a mode nobody chose.
inline const char* mode_key(Apply a) { return api::apply_wire(a); }
inline Apply mode_from_key(std::string_view key) {
    const Apply a = api::apply_from_wire(key);
    return a == Apply::Unknown ? Apply::AfterToolRound : a;
}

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

// Chords are live only while a turn runs and no queued message is being
// edited. Idle, Return in every spelling is the ordinary send, because
// there's no boundary to choose between.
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
        case Apply::Unknown: return "Unknown boundary";
    }
    return "Unknown boundary";
}

struct HintRow {
    std::string chord;
    std::string meaning;
};

// The hover card names all three, in the order a reader meets them: what
// Return does standing, the flip, then send now. Idle there's one honest
// row and a sentence, not chords that wouldn't do anything.
inline std::vector<HintRow> hint_rows(bool running, Apply standing) {
    if (!running)
        return {{"Return", "Send"}, {"", "The other chords work while a turn runs"}};
    return {
        {"Return", boundary_word(standing)},
        {"Cmd Shift Return", boundary_word(other_way(standing))},
        {"Cmd Opt Return", "Send now"},
    };
}

}  // namespace hanabi::send_chords
