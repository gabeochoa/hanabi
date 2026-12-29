#pragma once

#include <algorithm>
#include <climits>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace hanabi::snooze_wake {

using Seconds = std::int64_t;
using Millis = std::int64_t;

enum class State { Active, Due, Message, Settled, Trouble };

// What the catalog row says needs the reader now. Asking is a pending
// question or approval on the row itself; the rest are the status words
// the row carries. Review is not trouble -- a thread ready to look at can
// stay snoozed until its time.
enum class Trouble { None, Asking, Waiting, Blocked, Failed };

inline const char* trouble_name(Trouble t) {
    switch (t) {
        case Trouble::None: return "";
        case Trouble::Asking: return "asking";
        case Trouble::Waiting: return "waiting";
        case Trouble::Blocked: return "blocked";
        case Trouble::Failed: return "failed";
    }
    return "";
}

inline Trouble trouble_of_name(std::string_view name) {
    if (name == "asking") return Trouble::Asking;
    if (name == "waiting") return Trouble::Waiting;
    if (name == "blocked") return Trouble::Blocked;
    if (name == "failed") return Trouble::Failed;
    return Trouble::None;
}

struct Verdict {
    State state = State::Active;
    std::optional<Millis> wake_at_ms;
    Trouble trouble = Trouble::None;
    bool operator==(const Verdict&) const = default;
};

// A trouble transition this Mac watched happen, tied to the snooze it woke.
// The catalog row's clocks do not always move when a question parks
// mid-run, so the transition itself has to count, and it has to survive a
// restart -- otherwise a thread that woke before lunch parks again after
// it. A record for another snooze (a different stamp) wakes nothing.
struct ObservedWake {
    Seconds snoozed_at = 0;
    Trouble trouble = Trouble::None;
    Millis woke_at_ms = 0;
    bool operator==(const ObservedWake&) const = default;
};

// One snooze and everything that can end it. No `until` is a snooze with
// no wake time, which lives on this Mac only: on the server row a missing
// time already means "clear", so there is nothing honest to send.
struct Inputs {
    std::optional<Seconds> until;
    std::optional<Seconds> snoozed_at;
    Seconds now = 0;
    std::optional<Millis> last_run_complete_ms;
    std::optional<Millis> last_message_ms;
    Trouble trouble = Trouble::None;
    std::optional<ObservedWake> observed;
};

inline constexpr Verdict kStillParked{State::Active, std::nullopt};

inline constexpr Seconds kLargestSecondsInMillis = INT64_MAX / 1000;

inline Millis seconds_to_ms_saturating(Seconds s) {
    if (s < 0) return 0;
    if (s > kLargestSecondsInMillis) return INT64_MAX;
    return s * 1000;
}

inline std::optional<Millis> after_snooze_ms(std::optional<Seconds> snoozed_at,
                                             std::optional<Millis> event_ms) {
    if (!snoozed_at || !event_ms || *event_ms <= 0) return std::nullopt;
    if (*snoozed_at < 0 || *snoozed_at >= kLargestSecondsInMillis) return std::nullopt;
    const Millis provably_after = (*snoozed_at + 1) * 1000;
    return *event_ms >= provably_after ? event_ms : std::nullopt;
}

inline bool is_earlier(Millis candidate, std::optional<Millis> current) {
    return !current || candidate < *current;
}

inline Verdict verdict(const Inputs& in) {
    // Trouble first, while the thread is still in it. A question parking
    // is also activity, and a run failing is also a run ending, so taking
    // the earliest clock here would call nearly every trouble wake a
    // message and the row could never say why it came back.
    std::optional<Millis> trouble_at;
    Trouble trouble = in.trouble;
    if (in.observed && in.snoozed_at &&
        in.observed->snoozed_at == *in.snoozed_at &&
        in.observed->trouble != Trouble::None && in.observed->woke_at_ms > 0) {
        trouble_at = in.observed->woke_at_ms;
        trouble = in.observed->trouble;
    } else if (in.trouble != Trouble::None) {
        // The transition happened while this Mac was not watching. The
        // row's own activity after the snooze, beside what the row says
        // now, is the evidence that is left.
        trouble_at = after_snooze_ms(in.snoozed_at, in.last_message_ms);
    }
    if (trouble_at &&
        (!in.until || *trouble_at < seconds_to_ms_saturating(*in.until)))
        return {State::Trouble, trouble_at, trouble};
    Verdict out = in.until && in.now >= *in.until
                      ? Verdict{State::Due, seconds_to_ms_saturating(*in.until)}
                      : kStillParked;
    if (const auto message_at = after_snooze_ms(in.snoozed_at, in.last_message_ms);
        message_at && is_earlier(*message_at, out.wake_at_ms))
        out = Verdict{State::Message, message_at};
    if (const auto settled_at =
            after_snooze_ms(in.snoozed_at, in.last_run_complete_ms);
        settled_at && is_earlier(*settled_at, out.wake_at_ms))
        out = Verdict{State::Settled, settled_at};
    return out;
}

inline Verdict verdict(Seconds snoozed_until, std::optional<Seconds> snoozed_at, Seconds now_sec,
                       std::optional<Millis> last_run_complete_ms,
                       std::optional<Millis> last_message_ms) {
    Inputs in;
    in.until = snoozed_until;
    in.snoozed_at = snoozed_at;
    in.now = now_sec;
    in.last_run_complete_ms = last_run_complete_ms;
    in.last_message_ms = last_message_ms;
    return verdict(in);
}

inline bool acknowledges_on_open(const Verdict& v) { return v.state != State::Active; }

inline std::optional<Seconds> due_at(Seconds snoozed_until, std::optional<Seconds> snoozed_at,
                                     Seconds now_sec,
                                     std::optional<Millis> last_run_complete_ms,
                                     std::optional<Millis> last_message_ms) {
    const Verdict v = verdict(snoozed_until, snoozed_at, now_sec, last_run_complete_ms,
                              last_message_ms);
    if (v.state != State::Active) return std::nullopt;
    return snoozed_until;
}

struct Partition {
    std::set<std::string> parked;
    std::map<std::string, Millis> wake_at_ms;
    bool operator==(const Partition&) const = default;
};

template <typename Map>
std::optional<std::int64_t> lookup(const Map& m, const std::string& key) {
    const auto it = m.find(key);
    if (it == m.end()) return std::nullopt;
    return it->second;
}

inline Partition partition(const std::map<std::string, Seconds>& snoozed_until,
                           const std::map<std::string, Seconds>& snoozed_at, Seconds now_sec,
                           const std::map<std::string, Millis>& last_run_complete_ms,
                           const std::map<std::string, Millis>& last_message_ms) {
    Partition out;
    for (const auto& [session_id, until] : snoozed_until) {
        const Verdict v = verdict(until, lookup(snoozed_at, session_id), now_sec,
                                  lookup(last_run_complete_ms, session_id),
                                  lookup(last_message_ms, session_id));
        if (v.wake_at_ms) out.wake_at_ms[session_id] = *v.wake_at_ms;
        else out.parked.insert(session_id);
    }
    return out;
}

inline std::optional<Millis> effective_attention_ms(std::optional<Millis> activity_ms,
                                                    std::optional<Millis> wake_at_ms) {
    if (!wake_at_ms) return activity_ms;
    if (!activity_ms) return wake_at_ms;
    return std::max(*activity_ms, *wake_at_ms);
}

}
