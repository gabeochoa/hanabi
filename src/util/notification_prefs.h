#pragma once

// ---------------------------------------------------------------------------
// The Quiet preset, its undo, and the defaults behind both.
//
// Quiet hours answer "not at night". This answers the other question, the one
// the reference's preset exists for: stop the session banners now, in one
// press, without hunting through every kind. One press has to be undoable in
// one press too, or nobody will use it twice -- so applying Quiet records the
// exact set it replaced, Undo Quiet puts that set back, and any hand edit
// afterwards forgets the snapshot, because a state the reader built by hand
// isn't Quiet any more and undoing into a stale set would be a surprise.
//
// The set is deliberately these switches and no others. Sound stays where it
// was, new installs keep their off, and the Dock badge and menu-bar chip keep
// counting: Quiet is about interruptions, not about hiding the state of the
// work. The chime and spoken alerts are interruptions, so they go with it.
// ---------------------------------------------------------------------------

#include <optional>

namespace hanabi::notification_prefs {

struct Prefs {
    bool show = true;
    bool blocked = false;
    bool waiting = false;
    bool finished = false;
    bool updates = false;
    bool chime = false;
    bool spoken = false;
    bool operator==(const Prefs&) const = default;
};

// What Quiet leaves behind: the master on, so the switches below it still
// read as choices rather than as a dark pane, and every session interruption
// off.
inline Prefs quiet() { return Prefs{true, false, false, false, false, false, false}; }

// Default notifications, for this install. An install that already existed
// when the kinds gained their switches defaults them on; a fresh one starts
// off, because nobody asked a new app to interrupt them. The caller knows
// which install it is, so the answer arrives as a fact rather than a guess.
inline Prefs defaults(bool kinds_on_by_default) {
    return Prefs{true, kinds_on_by_default, kinds_on_by_default,
                 kinds_on_by_default, kinds_on_by_default, false, false};
}

struct Preset {
    Prefs prefs;
    // The set the Quiet press replaced, while Quiet still stands untouched.
    std::optional<Prefs> before_quiet;

    [[nodiscard]] bool is_quiet() const { return prefs == quiet(); }
    [[nodiscard]] bool can_undo_quiet() const {
        return before_quiet.has_value() && is_quiet();
    }

    // Pressing Quiet from Quiet records nothing: the snapshot that matters is
    // the one from before the first press, and a second press shouldn't
    // replace it with Quiet itself.
    void apply_quiet() {
        if (is_quiet()) return;
        before_quiet = prefs;
        prefs = quiet();
    }

    bool undo_quiet() {
        if (!can_undo_quiet()) return false;
        prefs = *before_quiet;
        before_quiet.reset();
        return true;
    }

    void apply_defaults(bool kinds_on_by_default) {
        prefs = defaults(kinds_on_by_default);
        before_quiet.reset();
    }

    // A switch the reader moved themselves. Whatever Quiet replaced is no
    // longer the way back from here, so the snapshot goes.
    void hand_edit(const Prefs& next) {
        prefs = next;
        before_quiet.reset();
    }
};

}  // namespace hanabi::notification_prefs
