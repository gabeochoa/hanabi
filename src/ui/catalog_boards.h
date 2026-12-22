#pragma once

// ---------------------------------------------------------------------------
// The catalog boards, as pure derivations: Catch Up, Live Agents, Spaces,
// Nodes and one conversation's sub-agent roster.
//
// Every board here reads data the client already holds -- the conversation
// catalog, the child catalog, the Spaces list and its filing index, the node
// roster -- and nothing in this file fetches, invents a row, or guesses a
// fact the catalog doesn't carry. That last rule is the point of several
// shapes below:
//
//   * A live agent's clock says "active 45s ago", never an elapsed time.
//     The catalog carries no run-start stamp, and the reference only shows
//     "12m 04s" when an attached fold can say when the run began; this
//     client's fold can't, so no row here claims one.
//   * Catch Up takes the badge's suppressions, so a muted, snoozed,
//     archived or hidden thread doesn't come back through a side door.
//     A handled wait isn't among them only because this client doesn't
//     read handled state yet -- the options carry the set, so the lane
//     that reads it fills one field rather than rewriting the queue.
//   * A roster decides Failed first, off the state word, because a dead
//     run otherwise bands under Waiting on you and the one group a reader
//     most needs to see is the one that collapsed.
//
// The clock is an argument everywhere a sentence depends on it, and the
// derivations take their inputs by value, so tests/unit/test_catalog_boards
// holds all of it without a window. Behaviour follows the reference; the
// names are this client's.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../api/spaces_wire.h"
#include "../api/types.h"
#include "../ecs/sidebar_buckets.h"
#include "../ecs/thread_model.h"

namespace hanabi::boards {

using Row = api::SessionSummary;

// What only the app knows, gathered once per catalog revision by
// ecs/catalog_board_data.h. Sets rather than callbacks, so a derivation
// can be replayed in a test from exactly the inputs a frame had.
struct Options {
    ecs::model::VisibilityRules visibility;
    std::set<std::string> snoozed;   // a snooze still parks these
    std::set<std::string> asking;    // a question is really parked here
    std::set<std::string> unseen;    // the sidebar's own unseen mark
    std::set<std::string> handled;   // empty until this client reads it
    bool subagents_silenced = true;  // the notification switch, inverted
};

// The clock a row sorts and speaks by: the event clock when the server sent
// one, the catalog's activity second otherwise, 0 when neither is known.
// Zero is unknown here, never the epoch, and every order below puts an
// unknown clock behind a known one rather than first by accident.
inline std::int64_t clock_ms(const Row& s) {
    if (s.last_event_unix_ms && *s.last_event_unix_ms > 0)
        return *s.last_event_unix_ms;
    return s.updated_at > 0 ? s.updated_at * 1000 : 0;
}

namespace detail {

// Longest-waiting first, unknown clocks behind known ones, id as the tie
// break so an equal clock can't reshuffle a board between polls.
inline bool oldest_first(const Row* a, const Row* b) {
    const std::int64_t ca = clock_ms(*a), cb = clock_ms(*b);
    if ((ca > 0) != (cb > 0)) return ca > 0;
    if (ca != cb) return ca < cb;
    return a->id < b->id;
}

inline bool newest_first(const Row* a, const Row* b) {
    const std::int64_t ca = clock_ms(*a), cb = clock_ms(*b);
    if ((ca > 0) != (cb > 0)) return ca > 0;
    if (ca != cb) return ca > cb;
    return a->id < b->id;
}

// Roots and children as one row set, one row an id. A child the root catalog
// also names keeps the root catalog's copy, which is the copy the sidebar
// draws; two opinions about one thread is the bug this prevents.
inline std::vector<const Row*> one_row_an_id(
    const std::vector<Row>& roots, const std::vector<Row>& children,
    const std::vector<const Row*>& extra = {}) {
    std::vector<const Row*> out;
    out.reserve(roots.size() + children.size() + extra.size());
    std::unordered_set<std::string_view> seen;
    seen.reserve(roots.size() + children.size() + extra.size());
    for (const auto* rows : {&roots, &children})
        for (const Row& s : *rows)
            if (!s.id.empty() && seen.insert(s.id).second) out.push_back(&s);
    for (const Row* s : extra)
        if (s != nullptr && !s->id.empty() && seen.insert(s->id).second)
            out.push_back(s);
    return out;
}

inline bool hidden(const Row& s, const Options& o) {
    // Hidden for a board is hidden, whatever the list is showing: "show
    // hidden sessions" is a way to look at the machinery, not a request
    // to be walked through it. The badge reads it the same way.
    ecs::model::VisibilityRules rules = o.visibility;
    rules.showHidden = false;
    return ecs::model::is_hidden_session(s, rules);
}

}  // namespace detail

// ── Catch Up ────────────────────────────────────────────────────────────────

struct Stop {
    const Row* row = nullptr;
    std::string reason;  // the sidebar's own words for this state
    int pile = 0;        // 0 wants you, 1 finished unseen
};

// Why a stop is in the walk, or nothing when it isn't one. A parked question
// outranks the catalog's word, because the catalog can still say "working"
// about a run that stopped to ask.
inline std::string catch_up_reason(const Row& s, const Options& o) {
    if (o.asking.count(s.id)) return "Waiting for your answer";
    // A done thread wears Ready, and the catalog's attention reading calls
    // Ready a review. The tag is the more specific fact: it's a finish, and
    // it joins the walk only while its newest words are unseen.
    if (s.tag == api::ThreadTag::Done) return {};
    switch (ecs::model::attention_kind(s)) {
        case ecs::model::AttentionKind::Blocked: return "Blocked";
        case ecs::model::AttentionKind::Failed: return "Failed";
        case ecs::model::AttentionKind::Review: return "Waiting on you";
        case ecs::model::AttentionKind::None: break;
    }
    return {};
}

inline bool suppressed(const Row& s, const Options& o) {
    return s.muted || o.snoozed.count(s.id) != 0 ||
           ecs::model::is_archived(s) || o.handled.count(s.id) != 0 ||
           detail::hidden(s, o) ||
           (o.subagents_silenced && !s.parent_id.empty());
}

// Blocked, failed and waiting first, then finishes unseen since the last
// look, longest-waiting first in each pile. A finish is a thread the catalog
// calls done whose newest words the reader hasn't seen, read off the same
// unseen mark the sidebar draws -- a thread nobody ever opened has no mark,
// so an old catalog doesn't turn the walk into an archive.
inline std::vector<Stop> catch_up_queue(const std::vector<const Row*>& rows,
                                        const Options& o) {
    std::vector<Stop> wants, finishes;
    for (const Row* s : rows) {
        if (suppressed(*s, o)) continue;
        if (std::string reason = catch_up_reason(*s, o); !reason.empty()) {
            wants.push_back({s, std::move(reason), 0});
        } else if (s->tag == api::ThreadTag::Done && o.unseen.count(s->id)) {
            finishes.push_back({s, "Finished", 1});
        }
    }
    const auto order = [](std::vector<Stop>& pile) {
        std::stable_sort(pile.begin(), pile.end(), [](const Stop& a, const Stop& b) {
            return detail::oldest_first(a.row, b.row);
        });
    };
    order(wants);
    order(finishes);
    wants.insert(wants.end(), finishes.begin(), finishes.end());
    return wants;
}

// The walk over that live queue. Reading a stop puts the next one up on its
// own and Next is for skipping, so what was read is the only thing the walk
// remembers: the queue itself is re-derived whenever the catalog moves, and
// a thread that resolved itself elsewhere simply stops being a stop. There
// is no wrap, because a walk has an end and reaching it is the point.
struct Walk {
    std::set<std::string> read;
    std::size_t index = 0;
    std::string current;

    void start() {
        read.clear();
        index = 0;
        current.clear();
    }

    // The queue as this walk still owes it, in queue order.
    [[nodiscard]] std::vector<const Stop*> owed(const std::vector<Stop>& queue) const {
        std::vector<const Stop*> out;
        out.reserve(queue.size());
        for (const Stop& s : queue)
            if (!read.count(s.row->id)) out.push_back(&s);
        return out;
    }

    // Put the walk back on its stop after the queue moved. The current stop
    // wins while it still exists, so an arrival ahead of it doesn't swap the
    // card under the reader; a stop that left hands its place to the next.
    void reconcile(const std::vector<const Stop*>& owed) {
        for (std::size_t i = 0; i < owed.size(); ++i)
            if (owed[i]->row->id == current) {
                index = i;
                return;
            }
        index = std::min(index, owed.size());
        current = index < owed.size() ? owed[index]->row->id : std::string();
    }

    [[nodiscard]] const Stop* stop(const std::vector<const Stop*>& owed) const {
        return index < owed.size() ? owed[index] : nullptr;
    }
    [[nodiscard]] bool at_end(const std::vector<const Stop*>& owed) const {
        return index >= owed.size();
    }
    // "2 of 7": what this walk has read counts toward both halves, so
    // reading the first of seven puts the reader on 2 of 7 rather than
    // renumbering the walk under them.
    [[nodiscard]] std::string counter(const std::vector<const Stop*>& owed) const {
        const std::size_t total = read.size() + owed.size();
        if (total == 0) return {};
        const std::size_t at = std::min(read.size() + index + 1, total);
        return std::to_string(at) + " of " + std::to_string(total);
    }

    void next(const std::vector<const Stop*>& owed) {
        index = std::min(index + 1, owed.size());
        current = index < owed.size() ? owed[index]->row->id : std::string();
    }
    void back(const std::vector<const Stop*>& owed) {
        if (index > 0) --index;
        index = std::min(index, owed.empty() ? 0 : owed.size() - 1);
        current = index < owed.size() ? owed[index]->row->id : std::string();
    }
    // The stop being read, owed no longer. The index stays where it is, so
    // the next stop slides into the card without anyone pressing Next.
    std::string read_current(const std::vector<const Stop*>& owed) {
        const Stop* s = stop(owed);
        if (s == nullptr) return {};
        const std::string id = s->row->id;
        read.insert(id);
        current.clear();
        return id;
    }
};

// ── Live Agents ─────────────────────────────────────────────────────────────

struct LiveRow {
    const Row* row = nullptr;
    bool needs_you = false;
    bool asking = false;  // a question is really parked here
};

// Every running agent plus every agent parked on a person, since a waiting
// row with a pending question isn't running and leaving it off would hide
// exactly the first row. A failed or finished thread isn't live however much
// it wants a look, so neither is here. Hidden machinery stays out; a mute or
// a snooze doesn't stop a run, so neither takes a running agent off a board
// whose whole job is saying what's running.
inline std::vector<LiveRow> live_agents(const std::vector<const Row*>& rows,
                                        const Options& o) {
    std::vector<LiveRow> needs, running;
    for (const Row* s : rows) {
        if (detail::hidden(*s, o)) continue;
        const bool asking = o.asking.count(s->id) != 0;
        const bool parked =
            asking || s->tag == api::ThreadTag::Blocked ||
            s->tag == api::ThreadTag::Waiting ||
            (s->state == api::ThreadState::Attention &&
             s->tag == api::ThreadTag::None);
        if (parked && !ecs::model::is_archived(*s))
            needs.push_back({s, true, asking});
        else if (s->state == api::ThreadState::Running)
            running.push_back({s, false, asking});
    }
    // Needs you longest-waiting first. Running rows have no known start, so
    // they keep activity order behind that pile rather than wearing an order
    // that claims to know which run began first.
    std::stable_sort(needs.begin(), needs.end(), [](const LiveRow& a, const LiveRow& b) {
        return detail::oldest_first(a.row, b.row);
    });
    std::stable_sort(running.begin(), running.end(),
                     [](const LiveRow& a, const LiveRow& b) {
                         return detail::newest_first(a.row, b.row);
                     });
    needs.insert(needs.end(), running.begin(), running.end());
    return needs;
}

// "active 45s ago", and nothing at all when the catalog carries no clock for
// the row. A clock ahead of this machine's reads "active now" rather than a
// negative, which is the sidebar age's own clamp.
inline std::string active_ago(std::int64_t at_ms, std::int64_t now_ms) {
    if (at_ms <= 0 || now_ms <= 0) return {};
    std::int64_t s = (now_ms - at_ms) / 1000;
    if (s < 5) return "active now";
    if (s < 60) return "active " + std::to_string(s) + "s ago";
    if (s < 3600) return "active " + std::to_string(s / 60) + "m ago";
    if (s < 86400) return "active " + std::to_string(s / 3600) + "h ago";
    return "active " + std::to_string(s / 86400) + "d ago";
}

// ── Spaces ──────────────────────────────────────────────────────────────────

struct SpaceCard {
    const api::spaces::Space* space = nullptr;
    std::vector<const Row*> chats;  // newest first, as the sidebar reads them
};

// One card a Space, in the Spaces list's own order, holding the chats the
// filing index filed in it. Both halves are the stores the sidebar reads, so
// the grid can't disagree with the sidebar about what exists. A Space with
// no chats is still a Space the viewer belongs to and still gets its card;
// what doesn't get a row is a chat nobody filed anywhere.
inline std::vector<SpaceCard> space_cards(const std::vector<api::spaces::Space>& spaces,
                                          const std::vector<Row>& roots,
                                          const Options& o) {
    std::unordered_map<std::string_view, std::size_t> at;
    std::vector<SpaceCard> out;
    out.reserve(spaces.size());
    for (const api::spaces::Space& s : spaces) {
        at.emplace(s.id, out.size());
        out.push_back({&s, {}});
    }
    for (const Row& s : roots) {
        if (s.space_group.rfind("space:", 0) != 0) continue;
        if (ecs::model::is_archived(s) || detail::hidden(s, o) ||
            !ecs::model::sidebar_visible(s, o.visibility))
            continue;
        const auto it = at.find(std::string_view(s.space_group).substr(6));
        if (it != at.end()) out[it->second].chats.push_back(&s);
    }
    for (SpaceCard& card : out)
        std::stable_sort(card.chats.begin(), card.chats.end(), detail::newest_first);
    return out;
}

inline std::string space_role(const api::spaces::Space& s) {
    if (s.myRole == "ADMIN") return "Admin";
    if (s.myRole == "OWNER") return "Owner";
    if (s.myRole == "MEMBER") return "Member";
    if (s.myRole == "SUBSCRIBER") return "Subscriber";
    return {};  // a role this build doesn't know isn't one it names
}

// Who can see it, in the words Space settings already uses. Silence when the
// list didn't carry a visibility: "Private" would be a guess about exactly
// the fact a reader opens this page to check.
inline std::string space_visibility(const api::spaces::Space& s) {
    if (s.visibility == "PRIVATE") return "Private";
    if (s.visibility == "PUBLIC") return "Anyone at the company";
    return {};
}

inline std::string chat_count(std::size_t n) {
    return n == 1 ? "1 chat" : std::to_string(n) + " chats";
}

// ── Nodes ───────────────────────────────────────────────────────────────────

enum class NodeSection { Compute, Unlisted, Other };

inline const char* node_section_title(NodeSection s) {
    switch (s) {
        case NodeSection::Compute: return "Compute";
        case NodeSection::Unlisted: return "Not on the roster";
        case NodeSection::Other: return "Other";
    }
    return "";
}

struct NodeRow {
    std::string id;
    const api::NodeInfo* node = nullptr;  // null: attached, not announcing
    NodeSection section = NodeSection::Other;
    std::vector<const Row*> holders;  // newest first
};

// Leased compute, then nodes threads are attached to that the roster doesn't
// name, then everything else. The middle section is the honest one: a thread
// can hold a box that stopped announcing, and dropping that attachment would
// make the tab agree with the roster by losing the thread.
inline NodeSection node_section(const api::NodeInfo& n) {
    return n.host_class == "container" || n.host_class == "linux_server"
               ? NodeSection::Compute
               : NodeSection::Other;
}

inline std::vector<NodeRow> node_allocation(const std::vector<api::NodeInfo>& roster,
                                            const std::vector<const Row*>& rows) {
    std::vector<NodeRow> out;
    std::unordered_map<std::string, std::size_t> at;
    for (const api::NodeInfo& n : roster) {
        if (n.id.empty() || at.count(n.id)) continue;
        at.emplace(n.id, out.size());
        out.push_back({n.id, &n, node_section(n), {}});
    }
    for (const Row* s : rows) {
        if (s->attached_nodes.empty()) continue;
        std::unordered_set<std::string_view> held;
        for (const std::string& id : s->attached_nodes) {
            if (id.empty() || !held.insert(id).second) continue;
            auto it = at.find(id);
            if (it == at.end()) {
                it = at.emplace(id, out.size()).first;
                out.push_back({id, nullptr, NodeSection::Unlisted, {}});
            }
            out[it->second].holders.push_back(s);
        }
    }
    for (NodeRow& n : out)
        std::stable_sort(n.holders.begin(), n.holders.end(), detail::newest_first);
    const auto rank = [](NodeSection s) {
        return s == NodeSection::Compute ? 0 : s == NodeSection::Unlisted ? 1 : 2;
    };
    std::stable_sort(out.begin(), out.end(), [&](const NodeRow& a, const NodeRow& b) {
        if (rank(a.section) != rank(b.section)) return rank(a.section) < rank(b.section);
        return a.id < b.id;
    });
    return out;
}

// The two-catalog spellings, for tests and one-off callers. The app
// gathers one row an id once and hands it to every board, because
// hashing the whole catalog three times a catalog change was most of
// what deriving the boards cost.
inline std::vector<Stop> catch_up_queue(const std::vector<Row>& roots,
                                        const std::vector<Row>& children,
                                        const Options& o) {
    return catch_up_queue(detail::one_row_an_id(roots, children), o);
}
inline std::vector<LiveRow> live_agents(const std::vector<Row>& roots,
                                        const std::vector<Row>& children,
                                        const Options& o) {
    return live_agents(detail::one_row_an_id(roots, children), o);
}
inline std::vector<NodeRow> node_allocation(const std::vector<api::NodeInfo>& roster,
                                            const std::vector<Row>& roots,
                                            const std::vector<Row>& children) {
    return node_allocation(roster, detail::one_row_an_id(roots, children));
}
inline std::vector<const Row*> one_row_an_id(const std::vector<Row>& roots,
                                             const std::vector<Row>& children) {
    return detail::one_row_an_id(roots, children);
}

// ── One conversation's sub-agents ───────────────────────────────────────────

struct RosterEntry {
    const Row* row = nullptr;
    int depth = 1;  // spawns down from the conversation the pane is about
};

struct Roster {
    std::vector<RosterEntry> failed;
    std::vector<RosterEntry> working;
    std::vector<RosterEntry> finished;
    [[nodiscard]] std::size_t total() const {
        return failed.size() + working.size() + finished.size();
    }
};

// Failed is decided first and read off the state word, since a dead run
// bands under Waiting on you in the catalog's own classification. Working
// holds everything still in flight, a blocked lane included -- it hasn't
// finished for being stuck -- and Finished is the rest.
inline int roster_group(const Row& s, const Options& o) {
    if (s.status == "failed" || s.tag == api::ThreadTag::Failed) return 0;
    if (o.asking.count(s.id) || s.state == api::ThreadState::Running ||
        s.state == api::ThreadState::Working ||
        (s.state == api::ThreadState::Attention &&
         s.tag != api::ThreadTag::Review) ||
        s.tag == api::ThreadTag::Blocked || s.tag == api::ThreadTag::Waiting)
        return 1;
    return 2;
}

// The whole subtree, not the direct children, because the lanes run three
// spawns down and a direct list shows the settled holders and none of the
// work. The walk carries its visited set: parent links come off the wire, and
// a cycle in them is a hang rather than a roster unless something says so.
inline Roster subagent_roster(std::string_view parent, const std::vector<Row>& roots,
                              const std::vector<Row>& children, const Options& o,
                              const std::vector<const Row*>& extra = {}) {
    Roster out;
    if (parent.empty()) return out;
    std::unordered_map<std::string_view, std::vector<const Row*>> by_parent;
    for (const Row* s : detail::one_row_an_id(roots, children, extra))
        if (!s->parent_id.empty()) by_parent[s->parent_id].push_back(s);

    std::unordered_set<std::string_view> visited{parent};
    std::vector<std::pair<const Row*, int>> queue;
    const auto take = [&](std::string_view id, int depth) {
        const auto it = by_parent.find(id);
        if (it == by_parent.end()) return;
        for (const Row* child : it->second)
            if (visited.insert(child->id).second) queue.emplace_back(child, depth);
    };
    take(parent, 1);
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const auto [row, depth] = queue[i];
        take(row->id, depth + 1);
        if (detail::hidden(*row, o) || ecs::model::is_archived(*row)) continue;
        std::vector<RosterEntry>* groups[] = {&out.failed, &out.working, &out.finished};
        groups[roster_group(*row, o)]->push_back({row, depth});
    }
    for (auto* group : {&out.failed, &out.working, &out.finished})
        std::stable_sort(group->begin(), group->end(),
                         [](const RosterEntry& a, const RosterEntry& b) {
                             return detail::newest_first(a.row, b.row);
                         });
    return out;
}

// What a roster or board row says its thread is doing, in one vocabulary.
// The state word decides Failed here too, so a row in the failed group can't
// wear "Blocked" beside it.
inline std::string status_words(const Row& s, const Options& o) {
    if (o.asking.count(s.id)) return "Waiting for your answer";
    if (s.status == "failed" || s.tag == api::ThreadTag::Failed) return "Failed";
    if (s.state == api::ThreadState::Running) return "Working";
    if (s.state == api::ThreadState::Working) return "Working";
    switch (ecs::model::attention_kind(s)) {
        case ecs::model::AttentionKind::Blocked: return "Blocked";
        case ecs::model::AttentionKind::Failed: return "Failed";
        case ecs::model::AttentionKind::Review: return "Waiting on you";
        case ecs::model::AttentionKind::None: break;
    }
    if (s.tag == api::ThreadTag::Done) return "Finished";
    return std::string(ecs::model::status_label(ecs::model::status_glyph(s)));
}

}  // namespace hanabi::boards
