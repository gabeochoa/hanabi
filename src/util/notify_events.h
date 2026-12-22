#pragma once

// ---------------------------------------------------------------------------
// Which threads deserve a notification this refresh, and what the banners say.
//
// The old rule was a COUNT: notify when the number of blocked threads goes up.
// That misses the case that matters most on a busy day -- one thread unblocks
// while another blocks, the count is unchanged, and the new one never tells
// you. The rule after it got the transitions right and then threw most of them
// away: it picked ONE event per refresh and a thirty-second rate limit dropped
// the rest while the snapshot advanced, so a busy afternoon lost banners
// silently. This file keeps the differ and replaces everything after it, the
// way the reference does it:
//
//   * Presence in both polls keys a transition, so a dropped poll doesn't
//     look like three agents finishing, and a first sighting is never news.
//   * Hidden, archived and snoozed threads are silent whatever they say;
//     muted threads too; a routine automation finish is out unless the
//     reader pinned it, while one that blocks still speaks. The conversation
//     in front of the reader doesn't banner, and every other one does.
//   * Failed alerts as blocked. A question or approval parking mid-run
//     arrives here as Waiting (the caller folds pending asks into the
//     activity), so it alerts even when the catalog row didn't move.
//   * Events batch per kind, children apart from roots: one chat by name in
//     the subtitle, several as "N chats: A, B, +k". A Sensitive thread never
//     puts its name in a banner -- it counts toward N and toward +k, and
//     that's all it contributes. Nothing is rate-limited away.
//
// Pure throughout -- no clock, no AppKit, no session type -- because the
// interesting cases are exactly the ones a wall-clock test cannot reach, and
// the privacy rules are the whole point of the spoken half.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace hanabi::notify {

// What a thread is doing, reduced to the states a notification cares about.
// Running is its own state rather than part of Other: the one-shot finish
// watch has to see a run end even when it ends quietly, with no done tag.
enum class Activity {
    Other,     // idle, archived -- nothing to say
    Running,   // a run is live
    Blocked,   // waiting on the user
    Failed,    // the run died; it alerts as blocked
    Finished,  // reached a done/ready state
    Waiting,   // asked something and is waiting on the answer
};

struct Event {
    // Approval is its own kind for the category, the batch and the spoken
    // words, even though the waiting switch is what admits it.
    enum class Kind { Blocked, Finished, Waiting, Approval };
    Kind kind;
    std::string id;
    std::string title;
    bool child = false;
    bool sensitive = false;
    bool one_shot = false;  // "Notify me when finished", not a kind switch
};

// A hash map, because this holds every catalog row and the frame asks
// it about every one of them on each catalog change. Ordered iteration
// was never part of the bargain.
using Snapshot = std::unordered_map<std::string, Activity>;

// Which threads are somebody else's child. Membership comes from the session
// model's own parent link, never from a title: a thread called "sub-agent" is
// not one, and a real child whose title says nothing still is.
using Children = std::set<std::string>;

// What the reader asked to be told about.
struct Wants {
    bool subagents = false;  // sub-agent transitions raise a banner
    bool finished = true;
    bool blocked = true;
    bool waiting = true;
};

// Everything the gate needs to know about one thread that moved. The caller
// gathers these only for threads whose activity changed, so a catalog of
// thousands doesn't pay for maps to report a handful.
struct Facts {
    std::string title;
    bool muted = false;
    bool child = false;
    // Hidden, archived or snoozed. One bit, because the gate treats them the
    // same and three bits would invite a caller to forget one.
    bool silent = false;
    bool sensitive = false;
    bool routine_automation = false;  // automation-born and not pinned
    bool focused = false;             // on screen in the key window
    bool approval = false;            // the wait is an approval, not a question
};
using FactsById = std::map<std::string, Facts>;

inline bool kind_wanted(Event::Kind kind, const Wants& wants) {
    switch (kind) {
        case Event::Kind::Blocked: return wants.blocked;
        case Event::Kind::Finished: return wants.finished;
        case Event::Kind::Waiting:
        case Event::Kind::Approval: return wants.waiting;
    }
    return false;
}

// The gate one moved thread passes, or doesn't. `one_shot` is the reader's
// explicit "tell me when this one finishes": it outranks the kind switches,
// the sub-agent switch, a routine automation's quiet finish and a mute the
// reader themselves overrode for this run, and it outranks nothing else --
// hidden, archived and snoozed stay silent, and a thread already in front of
// the reader needs no banner.
inline bool admitted(Event::Kind kind, const Facts& f, const Wants& wants,
                     bool one_shot = false) {
    if (f.silent || f.focused) return false;
    if (one_shot) return true;
    if (f.muted) return false;
    if (f.child && !wants.subagents) return false;
    if (kind == Event::Kind::Finished && f.routine_automation) return false;
    return kind_wanted(kind, wants);
}

inline std::optional<Event::Kind> kind_of(Activity now, const Facts& f) {
    switch (now) {
        case Activity::Blocked:
        case Activity::Failed: return Event::Kind::Blocked;
        case Activity::Waiting:
            return f.approval ? Event::Kind::Approval : Event::Kind::Waiting;
        case Activity::Finished: return Event::Kind::Finished;
        case Activity::Other:
        case Activity::Running: return std::nullopt;
    }
    return std::nullopt;
}

// Whether a run ended between these two polls, for the one-shot watch. A done
// or failed tag is the run saying so itself, even when no poll caught it
// running; a run that was live and now sits idle ended just as surely, only
// without a tag. Blocking and waiting aren't endings -- the run is parked,
// and the watch stays armed for the real one.
inline bool run_ended(Activity before, Activity now) {
    if (before == now) return false;
    if (now == Activity::Finished || now == Activity::Failed) return true;
    return before == Activity::Running && now == Activity::Other;
}

struct Gathered {
    std::vector<Event> events;
    // Watches this refresh consumed, whether or not a banner follows. A watch
    // on a thread that finished while hidden, or in front of the reader, is
    // spent: keeping it would fire it on some later run nobody asked about.
    std::vector<std::string> spent_watches;
};

// Transitions since `previous`. A thread absent from `previous` is new to us
// and is only recorded, never reported; one absent from `current` simply
// isn't here, so a dropped poll can't manufacture endings. Threads the gate
// refuses are still recorded by the caller's snapshot, so silence now cannot
// become a stale banner the moment a mute lifts.
inline Gathered gather(
    const Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current,
    const FactsById& facts, const Wants& wants = Wants{},
    const std::set<std::string>& finish_watches = {}) {
    Gathered out;
    for (const auto& [id, now] : current) {
        const auto prev = previous.find(id);
        if (prev == previous.end() || prev->second == now) continue;
        static const Facts kNone;
        const auto at = facts.find(id);
        const Facts& f = at == facts.end() ? kNone : at->second;
        const bool watched = finish_watches.count(id) != 0;
        if (watched && run_ended(prev->second, now)) {
            out.spent_watches.push_back(id);
            // A failed run the reader asked to hear about still isn't a
            // finish. It takes the blocked kind through the ordinary path
            // below when that path admits it, and stays quiet when it doesn't.
            if (now != Activity::Failed &&
                admitted(Event::Kind::Finished, f, wants, true)) {
                out.events.push_back({Event::Kind::Finished, id, f.title, f.child,
                                      f.sensitive, true});
                continue;  // one banner for one ending, never two
            }
            if (now != Activity::Failed) continue;
        }
        const auto kind = kind_of(now, f);
        if (kind && admitted(*kind, f, wants))
            out.events.push_back({*kind, id, f.title, f.child, f.sensitive, false});
    }
    return out;
}

inline std::vector<Event> transitions(
    const Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current,
    const FactsById& facts, const Wants& wants = Wants{}) {
    return gather(previous, current, facts, wants).events;
}

// The older, thinner call shape: titles, mutes, children and the routine
// automations, with nothing hidden, focused or Sensitive. Probes and tests
// that only have those facts keep speaking it.
inline std::vector<Event> transitions(
    const Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current,
    const std::map<std::string, std::string>& titles,
    const std::set<std::string>& muted = {},
    const Children& children = {},
    const Wants& wants = Wants{},
    const std::set<std::string>& automations = {}) {
    FactsById facts;
    for (const auto& [id, now] : current) {
        (void)now;
        Facts f;
        if (const auto t = titles.find(id); t != titles.end()) f.title = t->second;
        f.muted = muted.count(id) != 0;
        f.child = children.count(id) != 0;
        f.routine_automation = automations.count(id) != 0;
        facts[id] = std::move(f);
    }
    return transitions(previous, current, facts, wants);
}

// ---- Banners ---------------------------------------------------------------
// The title is the kind's fixed words and the names live in the subtitle.
// That's what lets the spoken half say an approval's title alone, and it's
// why a banner never carries a reply: there is nowhere here to put one.

inline std::string title_of(Event::Kind kind) {
    switch (kind) {
        case Event::Kind::Blocked: return "A run is blocked";
        case Event::Kind::Waiting: return "A run is waiting on you";
        case Event::Kind::Approval: return "An approval is waiting on you";
        case Event::Kind::Finished: return "A run finished";
    }
    return "A run finished";
}

// Each kind under its own category, twice over for children, so the system's
// own notification settings can make the same cut the app makes. The native
// layer puts the bundle's prefix in front of this.
inline std::string category_of(Event::Kind kind, bool child) {
    std::string out = child ? "session.child." : "session.";
    switch (kind) {
        case Event::Kind::Blocked: return out + "blocked";
        case Event::Kind::Waiting: return out + "waiting";
        case Event::Kind::Approval: return out + "approval";
        case Event::Kind::Finished: return out + "finished";
    }
    return out + "finished";
}

struct Banner {
    Event::Kind kind = Event::Kind::Finished;
    bool child = false;
    bool one_shot = false;
    std::string title;
    std::string subtitle;
    std::string category;
    // Every thread in the batch, in the order they moved. The tap opens the
    // first few and the count already told the reader about the rest, so a
    // long batch loses tabs but never loses the news.
    std::vector<std::string> ids;
};

inline constexpr std::size_t kNamesInSubtitle = 2;
inline constexpr std::size_t kTabsATapOpens = 4;  // the first, and three behind it

inline std::string subtitle_of(const std::vector<Event>& events) {
    std::vector<std::string> names;
    for (const Event& e : events)
        if (!e.sensitive && !e.title.empty() && names.size() < kNamesInSubtitle)
            names.push_back(e.title);
    if (events.size() <= 1) return names.empty() ? std::string() : names[0];
    std::string out = std::to_string(events.size()) + " chats";
    if (names.empty()) return out;
    out += ": ";
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i) out += ", ";
        out += names[i];
    }
    // Everything unnamed counts here, Sensitive threads included: the reader
    // learns how many, never which.
    if (const std::size_t rest = events.size() - names.size(); rest > 0)
        out += ", +" + std::to_string(rest);
    return out;
}

// One banner per kind and side of the tree, in the order the kinds first
// appeared, plus a banner of its own for each one-shot finish -- the reader
// asked about that thread by name, so it doesn't get folded into a count, and
// its sound rule (silent unless the chat has a tone) stays its own.
inline std::vector<Banner> banners(const std::vector<Event>& events) {
    std::vector<std::vector<Event>> groups;
    for (const Event& e : events) {
        if (e.one_shot) {
            groups.push_back({e});
            continue;
        }
        auto at = std::find_if(groups.begin(), groups.end(),
                               [&](const std::vector<Event>& g) {
                                   return !g[0].one_shot && g[0].kind == e.kind &&
                                          g[0].child == e.child;
                               });
        if (at == groups.end()) groups.push_back({e});
        else at->push_back(e);
    }
    std::vector<Banner> out;
    for (const auto& g : groups) {
        Banner b;
        b.kind = g[0].kind;
        b.child = g[0].child;
        b.one_shot = g[0].one_shot;
        b.title = title_of(b.kind);
        b.subtitle = subtitle_of(g);
        b.category = category_of(b.kind, b.child);
        for (const Event& e : g) b.ids.push_back(e.id);
        out.push_back(std::move(b));
    }
    return out;
}

// What tapping a banner does, as one pure function every poster shares: the
// first thread in front, up to three more behind it. The caller opens the
// behind list first and the focused one last, so the reader lands where the
// banner pointed. An empty banner routes nowhere rather than to a guess.
struct TapRoute {
    std::string focus;
    std::vector<std::string> behind;
};

inline TapRoute route_tap(const std::vector<std::string>& ids) {
    TapRoute out;
    std::set<std::string> seen;
    for (const std::string& id : ids) {
        if (id.empty() || !seen.insert(id).second) continue;
        if (out.focus.empty()) out.focus = id;
        else if (out.behind.size() + 1 < kTabsATapOpens) out.behind.push_back(id);
    }
    return out;
}

// A reply typed into a banner goes to the thread the tap would have focused.
// The category carries the field, so a batch has one field for several chats;
// the first is the one the subtitle named first.
inline std::string reply_target(const std::vector<std::string>& ids) {
    return route_tap(ids).focus;
}

// ---- The finished chime ----------------------------------------------------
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

// The finished run a cue should sound for, whatever the banner switches say.
// Muted, hidden and routine automation finishes stay silent for the same
// reasons they raise no banner; a finished run beside a blocked one still
// chimes. The conversation in front of the reader chimes too -- a cue isn't
// an interruption the way a banner is, and it's the one sound a reader who
// turned banners off kept.
inline std::optional<Event> finished_event(
    const Snapshot& previous,
    const std::vector<std::pair<std::string, Activity>>& current,
    const FactsById& facts, bool subagents = false) {
    Wants wants;
    wants.subagents = subagents;
    wants.blocked = wants.waiting = false;
    FactsById attending = facts;
    for (auto& [id, f] : attending) f.focused = false;
    const auto events = transitions(previous, current, attending, wants);
    if (events.empty()) return std::nullopt;
    return events.front();
}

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

// ---- Spoken alerts ---------------------------------------------------------
// What's said is the banner's title and the thread's name, never a reply. A
// Sensitive thread contributes its kind alone, and an approval says only the
// fixed words -- what's being approved isn't something to read out loud in a
// room the app knows nothing about.

enum class Focus { Off, On, Unknowable };

struct SpeechWants {
    bool master = false;
    bool blocked = true;   // the kinds are on when unset, under an off master
    bool waiting = true;
    bool finished = true;
};

inline bool speech_kind_wanted(Event::Kind kind, const SpeechWants& w) {
    switch (kind) {
        case Event::Kind::Blocked: return w.blocked;
        case Event::Kind::Finished: return w.finished;
        case Event::Kind::Waiting:
        case Event::Kind::Approval: return w.waiting;
    }
    return false;
}

// The gate over explicit inputs. A system Focus silences speech; a refused
// Focus permission leaves the answer unknowable, which isn't the same as off
// and doesn't silence anything by itself -- the reader turned speech on, and
// the app shouldn't invent a Focus it can't see. The events reaching here
// already passed the banner gate's mute, hidden, shelf and attending rules,
// so this adds only what speech itself owes.
inline bool speaks(const Event& e, const SpeechWants& w, Focus focus,
                   bool do_not_disturb = false, bool quiet_hours = false) {
    if (!w.master || do_not_disturb || quiet_hours) return false;
    if (focus == Focus::On) return false;
    return speech_kind_wanted(e.kind, w);
}

inline std::string utterance(const Event& e) {
    const std::string title = title_of(e.kind);
    if (e.kind == Event::Kind::Approval || e.sensitive || e.title.empty())
        return title;
    return title + ". " + e.title;
}

inline std::string utterance(const Banner& b) {
    if (b.kind == Event::Kind::Approval || b.subtitle.empty()) return b.title;
    return b.title + ". " + b.subtitle;
}

// ---- The Dock badge --------------------------------------------------------
// Attention, and nothing else: blocked, waiting and failed, plus whatever
// unmuted chat unread the caller has. Never muted, hidden, archived,
// snoozed, Sensitive, or a sub-agent the reader silenced.

struct BadgeRow {
    bool attention = false;
    bool muted = false;
    bool silent = false;
    bool sensitive = false;
    bool child = false;
};

inline int badge_count(const std::vector<BadgeRow>& rows, bool subagents,
                       int chat_unread = 0) {
    int n = std::max(0, chat_unread);
    for (const BadgeRow& r : rows) {
        if (!r.attention || r.muted || r.silent || r.sensitive) continue;
        if (r.child && !subagents) continue;
        ++n;
    }
    return n;
}

// The menu-bar chip's words, where the reference's preview puts them: working
// and needs-you, and a meeting time when there is one to show. Anything with
// nothing to say is omitted rather than drawn as a zero, and a meeting is a
// time alone -- never a name.
inline std::string menu_bar_chip(int working, int needs_you,
                                 const std::string& meeting_time = {}) {
    std::string out;
    const auto add = [&](const std::string& part) {
        if (!out.empty()) out += " \xc2\xb7 ";
        out += part;
    };
    if (working > 0) add(std::to_string(working) + " working");
    if (needs_you > 0) add(std::to_string(needs_you) + " needs you");
    if (!meeting_time.empty()) add(meeting_time);
    return out;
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
