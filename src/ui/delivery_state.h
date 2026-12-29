#pragma once

// What a send says about itself while it's still this Mac's problem.
//
// Every send used to wear one of three words -- Sending, Not sent,
// Queued -- whatever it had asked for and wherever it was actually
// standing. A steer looked like an ordinary message, a card waiting
// for a free slot on this Mac said it was sending, and a queued card
// the server held said nothing about when the run would read it. The
// words are decided here, once, from the facts the send carries, so
// the transcript and the queue can't describe the same message two
// ways. A settled message says nothing: its time is the label.

#include <string>

#include "../api/types.h"

namespace hanabi::delivery {

// The boundary a mid-turn message asked for, in the reader's words.
inline const char* boundary(api::Apply apply) {
    switch (apply) {
        case api::Apply::AfterToolRound: return "Steer";
        case api::Apply::EndOfTurn: return "End of turn";
        case api::Apply::Interrupt: return "Interrupt";
    }
    return "Steer";
}

inline std::string with_boundary(bool steering, api::Apply apply,
                                 const char* state) {
    if (!steering) return state;
    return std::string(boundary(apply)) + " \xc2\xb7 " + state;
}

// The footer under a bubble this Mac sent. Empty once the server owns
// an ordinary message, and empty for every row the server sent us; a
// steer the server just confirmed keeps its word until a refetch
// replaces it with the server's own row, because "delivered" is the
// fact the reader was waiting on.
inline std::string bubble_label(api::SyncState sync, bool steering,
                                api::Apply apply) {
    switch (sync) {
        case api::SyncState::Persisting:
            return with_boundary(steering, apply, "Sending\xe2\x80\xa6");
        case api::SyncState::Failed:
            return with_boundary(steering, apply, "Not sent");
        case api::SyncState::LocalOnly:
            return with_boundary(steering, apply, "On this Mac");
        case api::SyncState::Synced:
            return steering ? with_boundary(true, apply, "Delivered")
                            : std::string();
        case api::SyncState::None:
            return {};
    }
    return {};
}

// A bubble the reader can do something about. The automatic retry
// runs on its own clock, but the way back shouldn't wait for a hover
// to reveal an icon.
inline bool offers_retry(api::SyncState sync) {
    return sync == api::SyncState::Failed ||
           sync == api::SyncState::LocalOnly;
}

}  // namespace hanabi::delivery
