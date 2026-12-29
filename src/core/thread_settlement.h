#pragma once

// Whether a thread is settled, and why.
//
// Settled is this Mac's filing for work that has finished: quieter than
// the live list, much less final than archive, and undone by any new
// activity on the thread. It lives here as arithmetic over facts the
// caller gathers, because the sidebar carve, the row menu, the keyboard
// command and the badges all have to give the same answer, and none of
// them should own a second copy of the rules.
//
// Two kinds of input meet here and they don't get mixed up:
//
//   * what the reader said, kept per thread in a Record -- settle this,
//     keep this one active, never settle this one automatically; and
//   * what the clock and the catalog say right now, in Facts.
//
// An automatic settlement is DERIVED, never written down. A timer that
// wrote a record when a thread crossed seven idle days would need the app
// open at the right moment, would leave records behind when the rule was
// switched off, and couldn't say why a thread had moved. Deriving it
// means the rule, the clock and the last activity are the whole story,
// and turning the rule off gives every thread the rule had moved back.
// Only the reader's own acts are records, so the store grows with intent
// rather than with the catalog.
//
// New activity outranks a manual settlement. The record carries the
// activity it was made against, and a thread that has moved past it --
// a later stamp, or a higher sequence where the backend counts one --
// is active again without anyone having to notice and clear it. That
// watermark is also what makes un-settling stick: keeping a thread
// active records the activity it was kept at, and the automatic rules
// don't fire again for that same stretch of quiet. The next message
// starts a new stretch, and the rules apply to it normally.
//
// No backend Hanabi talks to reports a thread's linked change today, so
// Facts::linked arrives empty from every caller in the app. The rules
// still take it, because "settle when the change merged" and "keep a
// thread that has a change" are the same decision as the idle rule and
// belong in one place when a backend does report one. A change a message
// happened to mention is not a link, and nothing here guesses one.

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace hanabi::settlement {

inline constexpr int kMinIdleDays = 1;
inline constexpr int kMaxIdleDays = 90;
inline constexpr int kDefaultIdleDays = 7;
inline constexpr std::int64_t kDaySeconds = 24 * 60 * 60;

inline int clamped_days(int days) {
    return std::clamp(days, kMinIdleDays, kMaxIdleDays);
}

// Where a thread stood when somebody acted on it. The stamp alone isn't
// enough: two messages can share a second, and a thread settled between
// them would look unmoved. The sequence is zero where a backend doesn't
// count one, and then the stamp says what it can.
struct Activity {
    std::int64_t at = 0;   // unix seconds of the newest activity; 0 unknown
    std::int64_t seq = 0;  // the backend's own counter, where it has one
    bool operator==(const Activity&) const = default;
    [[nodiscard]] bool known() const { return at > 0 || seq > 0; }
};

// Has the thread moved since the watermark? A sequence only compares
// where both sides carry one, since zero means "not counted here"
// rather than "nothing happened".
inline bool moved_past(Activity now, Activity watermark) {
    if (watermark.at > 0 && now.at > watermark.at) return true;
    return watermark.seq > 0 && now.seq > watermark.seq;
}

enum class Reason { None, Manual, Idle, LinkedChange };

inline const char* reason_name(Reason r) {
    switch (r) {
        case Reason::Manual: return "manual";
        case Reason::Idle: return "idle";
        case Reason::LinkedChange: return "linked-change";
        case Reason::None: break;
    }
    return "active";
}

// What the reader said about one thread. An absent record means they
// haven't said anything, which is the ordinary case.
struct Record {
    // Settle this one, at this moment, against this activity.
    std::int64_t settled_at = 0;
    Activity settled_against;
    // Keep this one active. Only the stretch of quiet it was kept in is
    // exempt, so un-settling an idle thread doesn't exempt it forever.
    Activity kept_active_against;
    // Never settle this one automatically. Manual settling still works,
    // because opting out of a rule isn't opting out of the filing.
    bool auto_opt_out = false;

    bool operator==(const Record&) const = default;
    [[nodiscard]] bool empty() const {
        return settled_at == 0 && !kept_active_against.known() && !auto_opt_out;
    }
};

struct Rules {
    bool idle = false;
    int idle_days = kDefaultIdleDays;
    // Both need a backend that reports a linked change; see the header.
    bool linked_change = false;
    bool keep_with_linked_change = false;
    bool operator==(const Rules&) const = default;
};

enum class LinkedState { Open, Merged, Closed };

struct LinkedChange {
    LinkedState state = LinkedState::Open;
    bool operator==(const LinkedChange&) const = default;
};

// The catalog's answer about one thread, at the moment of asking.
struct Facts {
    Activity activity;
    bool archived = false;
    bool pinned = false;
    bool snoozed = false;
    bool active_work = false;
    bool pending_question = false;
    bool background_work = false;
    bool frozen = false;
    std::optional<LinkedChange> linked;
};

struct Verdict {
    bool settled = false;
    Reason reason = Reason::None;
    bool operator==(const Verdict&) const = default;
};

inline constexpr Verdict kActive{};

// Everything a whole-list caller reads once: the rules, the reader's
// records, and the clock the list is being drawn against. Callers round
// the clock, so a list rebuilds when a thread crosses the line rather
// than on every second that passes.
struct Inputs {
    Rules rules;
    std::map<std::string, Record> records;
    std::int64_t now = 0;
    bool operator==(const Inputs&) const = default;
    [[nodiscard]] Record record_for(const std::string& id) const {
        const auto it = records.find(id);
        return it == records.end() ? Record{} : it->second;
    }
};

// Why the automatic rules keep their hands off a thread, in one place:
// work in flight, a question waiting, something running behind it, a
// brake the server holds, or filing the reader already did by hand. A
// pin and a snooze both say where a thread belongs, and a rule that
// overruled either would be tidying against instructions.
inline bool auto_blocked(const Facts& f, const Record& r) {
    if (r.auto_opt_out) return true;
    if (r.kept_active_against.known() &&
        !moved_past(f.activity, r.kept_active_against))
        return true;
    return f.pinned || f.snoozed || f.active_work || f.pending_question ||
           f.background_work || f.frozen;
}

inline Verdict verdict(const Facts& f, const Record& r, const Rules& rules,
                       std::int64_t now) {
    // Archive is the more final filing and it wins the section. The
    // record stays, so unarchiving a thread nobody has touched since
    // puts it back where the reader left it.
    if (f.archived) return kActive;
    if (r.settled_at > 0) {
        if (!moved_past(f.activity, r.settled_against))
            return {true, Reason::Manual};
        // It moved, so it's live again. The rules below judge the new
        // stretch of quiet on its own merits rather than treating an
        // old record as an exemption.
    }
    if (auto_blocked(f, r)) return kActive;
    if (rules.linked_change && f.linked &&
        f.linked->state != LinkedState::Open)
        return {true, Reason::LinkedChange};
    if (!rules.idle || f.activity.at <= 0) return kActive;
    if (rules.keep_with_linked_change && f.linked) return kActive;
    const std::int64_t quiet =
        static_cast<std::int64_t>(clamped_days(rules.idle_days)) * kDaySeconds;
    if (now - f.activity.at >= quiet) return {true, Reason::Idle};
    return kActive;
}

inline Verdict verdict(const Facts& f, const std::string& id,
                       const Inputs& in) {
    return verdict(f, in.record_for(id), in.rules, in.now);
}

// The reader's three acts, as record edits. Each one keeps what it
// doesn't speak to: settling an opted-out thread by hand doesn't quietly
// opt it back in, and opting out doesn't un-settle anything.
inline Record settled_by_hand(Record r, Activity activity, std::int64_t now) {
    r.settled_at = now > 0 ? now : 1;
    r.settled_against = activity;
    r.kept_active_against = {};
    return r;
}

inline Record kept_active(Record r, Activity activity) {
    r.settled_at = 0;
    r.settled_against = {};
    r.kept_active_against = activity;
    return r;
}

inline Record with_auto_opt_out(Record r, bool opt_out) {
    r.auto_opt_out = opt_out;
    return r;
}

}  // namespace hanabi::settlement
