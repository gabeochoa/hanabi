#pragma once

// ---------------------------------------------------------------------------
// Which threads deserve a notification this refresh.
//
// The old rule was a COUNT: notify when the number of blocked threads goes up.
// That misses the case that matters most on a busy day -- one thread unblocks
// while another blocks, the count is unchanged, and the new one never tells
// you. It also cannot say WHICH thread, so the banner names whichever blocked
// thread happens to sort first.
//
// So the rule is per-thread instead: remember what each thread was doing last
// refresh, and report the transitions worth interrupting someone for. Kept as
// a pure function over ids and states -- no clock, no AppKit, no session type
// -- because the interesting cases (a thread appearing already-blocked, a
// thread that vanishes, the first refresh of all) are exactly the ones a
// wall-clock test cannot reach.
//
// The first observation of a thread NEVER notifies. Launching into a blocked
// inbox is not news, and a list refresh that returns a thread you have had for
// a week must not read as "this just happened".
// ---------------------------------------------------------------------------

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hanabi::notify {

// What a thread is doing, reduced to the states a notification cares about.
enum class Activity {
    Other,     // running, idle, archived — nothing to say
    Blocked,   // waiting on the user
    Finished,  // reached a done/ready state
    Waiting,   // asked something and is waiting on the answer
};

struct Event {
    enum class Kind { Blocked, Finished, Waiting };
    Kind kind;
    std::string id;
    std::string title;
};

using Snapshot = std::map<std::string, Activity>;

// Transitions since `previous`. A thread absent from `previous` is new to us
// and is only recorded, never reported.
//
// `muted` is the set of threads the user has silenced on this machine. They are
// dropped HERE rather than at the banner: the caller still records them in the
// next snapshot, so a thread that blocks while muted is already accounted for
// and unmuting it later cannot fire a banner about something that happened
// hours ago.
// Which threads are somebody else's child. Membership comes from the session
// model's own parent link, never from a title: a thread called "sub-agent" is
// not one, and a real child whose title says nothing still is.
using Children = std::set<std::string>;

// What the reader asked to be told about. Defaults are the behaviour that
// shipped before there were switches, so an absent preference changes nothing.
struct Wants {
    bool subagents = false;  // sub-agent transitions raise a banner
    bool finished = true;
    bool blocked = true;
    bool waiting = true;
};

inline std::vector<Event> transitions(
    const Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current,
    const std::map<std::string, std::string>& titles,
    const std::set<std::string>& muted = {},
    const Children& children = {},
    const Wants& wants = Wants{},
    const std::set<std::string>& automations = {}) {
    std::vector<Event> out;
    for (const auto& [id, now] : current) {
        auto prev = previous.find(id);
        if (prev == previous.end()) continue;
        if (prev->second == now) continue;
        if (muted.count(id) != 0) continue;
        if (!wants.subagents && children.count(id) != 0) continue;

        auto title = titles.find(id);
        const std::string label = title == titles.end() ? std::string{}
                                                        : title->second;
        if (now == Activity::Blocked && wants.blocked)
            out.push_back({Event::Kind::Blocked, id, label});
        else if (now == Activity::Waiting && wants.waiting)
            out.push_back({Event::Kind::Waiting, id, label});
        // An automation's run finishing is not news (the reference's 0.8.6):
        // it raises no banner unless the reader pinned the thread, which the
        // caller has already folded into `automations`. One that BLOCKS on
        // the reader still does.
        else if (now == Activity::Finished && automations.count(id) == 0 && wants.finished)
            out.push_back({Event::Kind::Finished, id, label});
    }
    return out;
}

inline std::optional<Event> native_event(
    const Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current,
    const std::map<std::string, std::string>& titles,
    const std::set<std::string>& muted = {},
    const Children& children = {},
    const Wants& wants = Wants{},
    const std::set<std::string>& automations = {}) {
    const auto events =
        transitions(previous, current, titles, muted, children, wants, automations);
    if (events.empty()) return std::nullopt;
    for (const auto& event : events)
        if (event.kind == Event::Kind::Blocked) return event;
    for (const auto& event : events)
        if (event.kind == Event::Kind::Waiting) return event;
    return events.front();
}

// The chime is a cue, not a notification, and it does not sit under the
// notifications master. A copy of the app that cannot hold a notification
// grant has no banners at all, which makes the chime the only cue its
// reader has; turning banners off must not take that with it. Quiet hours
// still silence it, because those are hours the reader named.
struct Cue {
    bool chime = false;
};

inline Cue cue_for(const std::optional<Event>& event, bool chime_on) {
    if (!event.has_value() || !chime_on) return Cue{};
    return Cue{event->kind == Event::Kind::Finished};
}

// The finished run a cue should sound for, whatever the banner switches
// say. Muted threads, children the reader did not ask about and routine
// automation finishes stay silent for the same reasons they raise no
// banner; a finished run beside a blocked one still chimes, which picking
// one event for both jobs could never do.
inline std::optional<Event> finished_event(
    const Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current,
    const std::map<std::string, std::string>& titles,
    const std::set<std::string>& muted = {},
    const Children& children = {}, bool subagents = false,
    const std::set<std::string>& automations = {}) {
    Wants wants;
    wants.subagents = subagents;
    wants.blocked = wants.waiting = false;
    const auto events =
        transitions(previous, current, titles, muted, children, wants, automations);
    if (events.empty()) return std::nullopt;
    return events.front();
}

inline Snapshot snapshot(
    const std::vector<std::pair<std::string, Activity>>& current) {
    Snapshot s;
    for (const auto& [id, activity] : current) s[id] = activity;
    return s;
}

// Advance a snapshot without rebuilding its map. Most catalog changes move a
// handful of threads in a catalog of thousands, and remaking every node to
// record those few was a visible share of a resize step. A size mismatch
// after the updates means something left, and only then is the snapshot
// remade -- a vanished thread that returns must read as first seen again.
inline void advance_snapshot(
    Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current) {
    for (const auto& [id, activity] : current) {
        auto it = previous.find(id);
        if (it == previous.end()) previous.emplace(id, activity);
        else it->second = activity;
    }
    if (previous.size() != current.size()) previous = snapshot(current);
}

}  // namespace hanabi::notify
