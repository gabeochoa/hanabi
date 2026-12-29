#pragma once

// Pure, graphics-free thread-model decision logic.
//
// This centralizes the HIGH-SIGNAL decisions the UI makes about a thread so
// they can be (a) shared by the render systems and (b) unit/e2e tested
// headlessly with no window, no UIContext, and no graphics backend. Nothing
// here draws — it only classifies. The sidebar/main-pane systems delegate to
// these so the tested logic IS the shipped logic (no duplicated copy).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "../api/catalog_packed.h"
#include "../api/types.h"
#include "../core/sidebar_query.h"

namespace ecs::model {

// The single notion the UI uses to decide whether a row "shouts". Only the
// Attention state earns a dot+bold in the sidebar.
inline bool is_attention(api::ThreadState s) {
    return s == api::ThreadState::Attention;
}

// ---- The status glyph, for EVERY surface that shows one -------------------
//
// One function, because "the sidebar and the tab bar disagree about this
// thread" is a bug the reader cannot resolve.
//
// What grows is the set of MEANINGS the wire carries and hanabi dropped --
// a freeze, a pause, the half of `waiting` that is not a review, and a
// question really parked in the thread. Asking had no value here at all,
// so a thread holding a question wore whatever its run's testimony said
// and the reader found out by opening it.
//
// PRECEDENCE, top to bottom. Frozen leads because nothing the reader does
// changes it and it can be true of a running thread at the same time.
// Asking follows: a pending question is the one thing on the row the
// reader can settle right now, and it stays true while the run that asked
// it is still live. Paused sits above Idle only, because a thread that is
// blocked AND not answering is still blocked first.
enum class StatusGlyph { Running, Asking, Blocked, Waiting, Done, Idle, Frozen, Paused };

inline StatusGlyph status_glyph(const api::SessionSummary& s) {
    if (s.frozen) return StatusGlyph::Frozen;
    if (s.asking) return StatusGlyph::Asking;
    if (s.tag == api::ThreadTag::Waiting) return StatusGlyph::Waiting;
    if (s.tag == api::ThreadTag::Blocked || s.tag == api::ThreadTag::Failed ||
        s.state == api::ThreadState::Attention)
        return StatusGlyph::Blocked;
    if (s.state == api::ThreadState::Running ||
        s.state == api::ThreadState::Working)
        return StatusGlyph::Running;
    if (s.tag == api::ThreadTag::Done || s.tag == api::ThreadTag::Review ||
        s.state == api::ThreadState::Ready)
        return StatusGlyph::Done;
    if (s.replies_paused) return StatusGlyph::Paused;
    return StatusGlyph::Idle;
}

// Whether a TAB draws this status at all. An IDLE tab draws nothing -- and
// only an idle one: a settled thread can still be Done, which wears the tick.
// Idle is "nothing to report", which an empty gutter already says, and a mark
// on every tab hides the ones that mean something.
// The reference app's IconTable returns nil on `IconSurface.tab` for `idle` and `unseen`;
// hanabi has no `unseen` glyph, so `Idle` is the whole of the rule here.
inline bool status_shows_on_tab(StatusGlyph g) {
    return g != StatusGlyph::Idle;
}

// What the mark means, in words -- the accessible name every surface gives it.
inline std::string_view status_label(StatusGlyph g) {
    switch (g) {
        case StatusGlyph::Running: return "Working";
        case StatusGlyph::Asking: return "Waiting for your answer";
        case StatusGlyph::Blocked: return "Blocked";
        case StatusGlyph::Waiting: return "Waiting on you";
        case StatusGlyph::Done: return "Ready for review";
        case StatusGlyph::Frozen: return "Frozen";
        case StatusGlyph::Paused: return "Replies paused";
        case StatusGlyph::Idle: return "Nothing to report";
    }
    return "";
}

// ---- Brakes, as the composer has to say them ------------------------------
//
// Two things stop a thread that its run's own state does not describe, and
// they are not the same brake:
//
//   FROZEN  — held by the server over a containment chain. Nothing the reader
//             does clears it and no message they send will be answered, so the
//             composer refuses input rather than accepting a message that goes
//             nowhere. Rides the catalog row, so the list marks it too.
//   HALTED  — no new run will start until someone resumes it. Input is still
//             worth taking (it queues), so this warns and does not refuse.
//             Attach-only, so the composer is the only surface that can say it.
//
// `by` on either brake is the SESSION at the root of it, never a person: when
// it names something other than this thread the brake was inherited, and the
// line says so rather than printing an id where a name belongs.
struct Brake {
    bool engaged = false;
    bool refuses_input = false;
    std::string caption;

    bool operator==(const Brake&) const = default;
};

inline Brake brake_for(const std::string& id, const api::SessionSummary* sum,
                       const api::Session* open, const std::string& haltNote = {}) {
    // `by` is a SESSION ID, never a person and never a name -- so it is not
    // printed. What the reader needs from it is one bit: is this thread's own
    // brake, or one it inherited.
    const auto line = [&](const std::string& head, const std::string& by,
                          const std::string& reason,
                          const std::string& fallback) {
        std::string out = head;
        if (!by.empty() && by != id) out += " by an ancestor thread";
        const std::string& tail = reason.empty() ? fallback : reason;
        if (!tail.empty()) out += " \xe2\x80\x94 " + tail;
        return out;
    };
    // Frozen first: it is the stronger of the two and the one that changes
    // what the composer will accept. A thread carrying both says the stronger.
    if (sum != nullptr && sum->frozen)
        return {true, true,
                line("Frozen", sum->frozen_by, sum->frozen_reason, "")};
    if (open != nullptr && open->halt_engaged()) {
        const bool byAncestor = !open->halted_by.empty() && open->halted_by != id;
        std::string caption =
            line("Halted", open->halted_by, open->halted_reason,
                 byAncestor ? "resume " + open->halted_by + " to lift the whole tree"
                            : "no run will start until it is resumed");
        if (!haltNote.empty()) caption += " (" + haltNote + ")";
        return {true, false, std::move(caption)};
    }
    if (!haltNote.empty()) return {true, false, "Halt (" + haltNote + ")"};
    return {};
}

// ---- The marks on a thread row --------------------------------------------
//
// One decision for the whole row, because drawing and the width budget have
// to agree: a hidden pin that still reserves its 20 points truncates the
// title for a mark nobody can see, and a drawn mark the budget didn't pay
// for pushes the age off the card. The renderer measures with this struct
// and then draws with the same one, so the two can't drift apart.
//
// The leading slot isn't in the trailing width and doesn't shrink when the
// status mark is off. That slot is also the fold chevron on a parent and the
// radio in a bulk selection, and the section headings align to it, so
// removing it row by row would leave titles starting in two places.

struct RowMarkChoices {
    bool status = true;
    bool pin = true;
    bool muted_bell = true;
    bool archive = true;
    bool last_updated = true;
    bool subagent_total = true;
    bool working_subagents = true;
};

struct RowMarks {
    bool status = false;
    bool pin = false;
    bool muted_bell = false;
    bool archive = false;
    bool last_updated = false;
    // Empty when the count column shouldn't draw at all.
    std::string subagent_label;
    // Whether the label takes the live colour. False whenever the working
    // half is hidden, since colour would give back what the digits withheld.
    bool subagent_live = false;
};

inline constexpr float kRowTrailingMarkW = 20.0f;
inline constexpr float kRowUnreadDotW = 22.0f;
// The count column is fixed while it draws, so ages line up down the list
// instead of chasing each row's digits.
inline constexpr float kRowSubagentCountW = 52.0f;

// ---- Sub-agent count, as the row draws it ---------------------------------
//
// Semantics are the reference's (`ChildActivity.label`), deliberately,
// because the two clients are read side by side and a row that means a
// different thing in each is worse than a row that shows nothing. With both
// halves shown, which is the default:
//
//   no children            -> "" (the column is not drawn at all)
//   all children live      -> "3"    in the live colour
//   some children live     -> "1/3"  in the live colour
//   no child live          -> "3"    in the settled colour
//
// The denominator earns its place only in the mixed case: when every child is
// working, "3/3" says nothing "3" did not. A bare number is therefore
// ambiguous between "all live" and "none live" BY DESIGN — the colour, not
// the digits, carries that, which is what keeps the column narrow enough to
// sit on a crowded row.
//
// One half alone has to stay honest about which half it is. The total alone
// is always the total, in the settled colour, because a mixed row reading
// "1" would be a count of nothing the column claims. The working count alone
// shows only while something works: a column of zeroes says less than an
// absent column, and it would keep the width the reader just gave back.
inline std::string sub_agent_label(const api::SessionSummary& s,
                                   bool show_total = true,
                                   bool show_working = true) {
    if (s.sub_agent_count <= 0 || (!show_total && !show_working)) return "";
    const int total = s.sub_agent_count;
    const int live = std::clamp(s.sub_agent_running_count, 0, total);
    if (!show_total) return live > 0 ? std::to_string(live) : "";
    if (!show_working) return std::to_string(total);
    if (live > 0 && live < total)
        return std::to_string(live) + "/" + std::to_string(total);
    return std::to_string(total);
}

// Whether the count should read as live (some child is still working) rather
// than settled. Drives the colour, which is the only thing distinguishing the
// two bare-number cases above.
// The age a sidebar row shows, in the reference's own ladder
// (SessionList.relativeAge): "now" under a minute, then minutes,
// then hours, then DAYS for as long as the thread is old -- "412d", never a
// week, a month, a year or a calendar date. One vocabulary keeps the column
// one width, and it never has to say what locale it is in. A clock ahead of
// this machine's reads "now" rather than a negative or a dash, which is the
// reference's clamp.
[[nodiscard]] inline std::string sidebar_age(std::int64_t updated_at,
                                             std::int64_t now) {
    if (updated_at <= 0) return "";
    std::int64_t s = now - updated_at;
    if (s < 0) s = 0;
    if (s < 60) return "now";
    if (s < 3600) return std::to_string(s / 60) + "m";
    if (s < 86400) return std::to_string(s / 3600) + "h";
    return std::to_string(s / 86400) + "d";
}

inline bool sub_agents_live(const api::SessionSummary& s) {
    return s.sub_agent_count > 0 && s.sub_agent_running_count > 0;
}

// Which marks this row draws. The facts the row itself knows come in beside
// the thread: a pin is redundant inside the pinned section, and an archived
// parent keeps its fold rather than gaining an archive mark, which is what
// both did before they were choices.
[[nodiscard]] inline RowMarks row_marks(const api::SessionSummary& s,
                                        const RowMarkChoices& choices,
                                        bool archived, bool in_pinned_section,
                                        bool has_children) {
    RowMarks marks;
    marks.status = choices.status;
    marks.pin = choices.pin && s.starred && !in_pinned_section;
    marks.muted_bell = choices.muted_bell && s.muted;
    marks.archive = choices.archive && archived && !has_children;
    marks.last_updated = choices.last_updated;
    marks.subagent_label =
        sub_agent_label(s, choices.subagent_total, choices.working_subagents);
    marks.subagent_live = choices.working_subagents && sub_agents_live(s) &&
                          !marks.subagent_label.empty();
    return marks;
}

[[nodiscard]] inline float row_marks_count_width(const RowMarks& marks) {
    return marks.subagent_label.empty() ? 0.0f : kRowSubagentCountW;
}

// Everything after the title, priced from the same marks the row draws. The
// age's measured width and the two marks that aren't choices -- the thread's
// own colour and the unread dot -- come in as facts.
[[nodiscard]] inline float row_marks_trailing_width(const RowMarks& marks,
                                                    float age_w,
                                                    bool thread_colour,
                                                    bool unread) {
    float width = (marks.last_updated ? age_w : 0.0f) +
                  row_marks_count_width(marks);
    if (thread_colour) width += kRowTrailingMarkW;
    if (unread) width += kRowUnreadDotW;
    if (marks.pin) width += kRowTrailingMarkW;
    if (marks.muted_bell) width += kRowTrailingMarkW;
    if (marks.archive) width += kRowTrailingMarkW;
    return width;
}

// ---- Smart-view membership predicates ----
// Home is a digest (not a simple filter) so it has no single predicate; the
// three filterable smart views do:
// The one attention classification the panels, the badges and Needs you
// all read, so a badge can never count a row its list doesn't show. The
// reference maps testimony "waiting" to review rather than blocked, and a
// thread that is still working counts only when it is flagged for review:
// a live run that once said "blocked" is not waiting on anyone now.
enum class AttentionKind { None, Blocked, Failed, Review };

template <typename Row>
inline AttentionKind attention_kind(const Row& s) {
    // A parked question wants the reader whether or not the run around it
    // is still going. It rides with Blocked, the way the boards already
    // put a really-asking row in Needs you.
    if (s.asking) return AttentionKind::Blocked;
    const bool working = s.state == api::ThreadState::Running ||
                         s.state == api::ThreadState::Working;
    if (working)
        return (s.tag == api::ThreadTag::Review ||
                s.state == api::ThreadState::Ready)
                   ? AttentionKind::Review
                   : AttentionKind::None;
    if (s.tag == api::ThreadTag::Failed) return AttentionKind::Failed;
    if (s.tag == api::ThreadTag::Blocked) return AttentionKind::Blocked;
    if (s.tag == api::ThreadTag::Waiting || s.tag == api::ThreadTag::Review ||
        s.state == api::ThreadState::Ready)
        return AttentionKind::Review;
    if (s.state == api::ThreadState::Attention) return AttentionKind::Blocked;
    return AttentionKind::None;
}

template <typename Row>
inline bool needs_you(const Row& s) {
    return attention_kind(s) != AttentionKind::None;
}

template <typename Row>
inline bool in_blocked_view(const Row& s) {
    // A failed thread rides with Blocked: it stopped and wants a person,
    // even though what it wants isn't a decision.
    const AttentionKind k = attention_kind(s);
    return k == AttentionKind::Blocked || k == AttentionKind::Failed;
}
template <typename Row>
inline bool in_review_view(const Row& s) {
    return attention_kind(s) == AttentionKind::Review;
}
template <typename Row>
inline bool in_starred_view(const Row& s) {
    return s.starred;
}
// Archived-ness as the whole app should ask it: the user's machine-local
// overlay when they have expressed one, the backend's own state otherwise.
template <typename Row>
inline bool is_archived(const Row& s) {
    // The server's own stamp counts as archived-ness the same way the state
    // word does, which is what makes a thread archived from the web or from
    // another Mac read as archived here. The local override still wins when
    // the user has expressed one -- it is the only thing that can say NOT
    // archived about a row the server has stamped, so Unarchive still means
    // something.
    return s.archive_override.value_or(s.state == api::ThreadState::Archived ||
                                       s.server_archived_at_ms > 0);
}
template <typename Row>
inline bool in_archived_view(const Row& s) {
    return is_archived(s);
}

// Whether a list update shows an archived thread WAKING: it was not working
// and now is -- someone pinged it and it started a run (Issues iss-xxxx, the
// owner's ask: "when you ping an archived thread and it starts working, it
// should unarchive the thread"). A thread archived WHILE it ran is not woken
// by the same run carrying on: only the edge from not-working to working
// counts, and only against a row this client had already seen.
inline bool is_working_state(api::ThreadState s) {
    return s == api::ThreadState::Running || s == api::ThreadState::Working;
}
inline bool wakes_from_archive(const api::SessionSummary& before, const api::SessionSummary& after) {
    return is_archived(after) && !is_working_state(before.state) && is_working_state(after.state);
}

// Whether Home may shelve this thread under Working for now.
//
// "Working" is wider than a live run, on purpose. A thread whose agent
// said it was working counts even when no run stands behind the
// testimony, and so does an idle-looking parent waiting on helpers
// that are still going: neither one wants the reader, which is the
// whole question this shelf asks. The settlement facts draw the
// background line in the same place, so the two sections below the
// live list can't disagree about work in flight.
//
// Anything that does want the reader stays out. needs_you already
// holds the failed, blocked, asking and review testimony, so the
// moment a run ends that way the row leaves this shelf by itself. A
// frozen thread stays out too: it isn't making progress, and shelving
// it with the threads that are would say it was. Pins, snoozes,
// settlement and archive aren't answered here, because the carve
// files those before it ever asks this.
inline bool shelves_as_working(const api::SessionSummary& s) {
    if (s.frozen || needs_you(s)) return false;
    return is_working_state(s.state) || s.sub_agent_running_count > 0 ||
           s.working_descendants.value_or(0) > 0;
}

// The order the sidebar list is in, and it is TWO statements, not one.
//
// The first is the pin. `docs/sidebar-model.md` has said since the model was
// written that Starred is "user-pinned, pinned to top", and for the whole of
// that time nothing consulted `starred` when ordering: a pinned thread sat
// wherever its last activity put it, wearing a 12px star, and the owner's "pinned
// threads arent there" is that. There are two things in this file called
// pinned -- this flag, and apply_row_order's PINNED PREFIX below, which is the
// drag order -- and the one that has a sort is not the one the user pins.
//
// The second is activity, newest first. The id tie-break is not cosmetic:
// `updated_at` is a whole number of seconds and a real catalog has plenty of
// rows sharing one, so without it the order among tied rows is whatever the
// sort algorithm happens to leave, and the list can reshuffle for no reason a
// person can see.
//
// Written as ONE comparator rather than a partition after the sort, and the
// reason is the sidebar's partial_sort: only the first `limit` members are
// ordered and the tail is left arbitrary, so a partition that pulled starred
// rows out of that tail would order them by nothing at all. A comparator is a
// total order over the whole vector however far the sort runs.
template <typename Row = api::SessionSummary>
inline bool sidebar_before(const Row* a,
                           const Row* b) {
    if (a->starred != b->starred) return a->starred;
    if (a->updated_at != b->updated_at) return a->updated_at > b->updated_at;
    return a->id < b->id;
}

// The reference's Oldest first (its 0.8.9, `RowOrder.oldestFirst`): the
// pin still lifts, then oldest CREATED first, a thread whose creation time is
// not known yet LAST, ties on the id ascending. Creation time is the one
// clock nothing the reader does can move, so opening a thread, replying in it
// or its agent finishing leaves its row where it was, and a new thread lands
// at the bottom. Unknown ranks last because a row the walk has not reached
// yet is unknown, not ancient.
template <typename Row = api::SessionSummary>
inline bool sidebar_oldest_before(const Row* a,
                                  const Row* b) {
    if (a->starred != b->starred) return a->starred;
    const bool ak = a->created_at > 0, bk = b->created_at > 0;
    if (ak != bk) return ak;
    if (ak && a->created_at != b->created_at) return a->created_at < b->created_at;
    return a->id < b->id;
}

template <typename Row = api::SessionSummary>
inline bool sidebar_newest_created_before(const Row* a,
                                          const Row* b) {
    // The reference reverses the whole oldest-first order rather than
    // re-sorting more cleanly, which puts missing creation stamps first
    // and reverses id ties. Pins are re-lifted by the carve after sorting,
    // so the pin inside the oldest comparator must not reverse with it.
    if (a->starred != b->starred) return a->starred;
    const bool ak = a->created_at > 0, bk = b->created_at > 0;
    if (ak != bk) return bk;
    if (ak && a->created_at != b->created_at) return a->created_at > b->created_at;
    return a->id > b->id;
}

using SidebarOrder = bool (*)(const api::SessionSummary*, const api::SessionSummary*);
inline SidebarOrder sidebar_order_for(const std::string& order) {
    if (order == "oldest")
        return sidebar_oldest_before<api::SessionSummary>;
    if (order == "newest")
        return sidebar_newest_created_before<api::SessionSummary>;
    return sidebar_before<api::SessionSummary>;
}

// ---- Manual sidebar row order (drag-to-reorder) ---------------------------
//
// The sidebar list is sorted by ACTIVITY — newest-touched first, recomputed
// every refresh. Dragging a row is therefore NOT a re-sort: there is no key to
// sort by. It is a second, standing statement about a handful of rows:
//
//   A manual order is a PINNED PREFIX of one folder. The rows the user has
//   arranged sit at the top of that folder in the order they were left in;
//   every row never touched keeps flowing underneath in activity order, and a
//   pinned row does not lose its place when something else gets busy.
//
// The prefix is capped so the concept stays a hand-curated shelf rather than a
// shadow copy of the list: a folder holding thousands of sessions persists at
// most kRowOrderMax ids, its rank map is that size, and each member costs one
// hash probe. Rows past the cap are not draggable — see the sidebar's drag
// gate — so the feature never silently declines to move something.
inline constexpr size_t kRowOrderMax = 64;

// Reorder `members` in place so the ids named in `order` come first, in that
// order, and everything else keeps the incoming (activity) order behind them.
//
// Deliberately NOT a comparison sort of the whole vector: a partition is one
// linear pass plus a sort of the pinned head, which is bounded by kRowOrderMax
// however long the member list is.
inline void apply_row_order(std::vector<const api::SessionSummary*>& members,
                            const std::vector<std::string>& order) {
    if (order.empty() || members.size() < 2) return;
    std::unordered_map<std::string, size_t> rank;
    rank.reserve(order.size());
    for (size_t i = 0; i < order.size(); ++i) rank.emplace(order[i], i);

    auto pinnedEnd = std::stable_partition(
        members.begin(), members.end(),
        [&](const api::SessionSummary* s) { return rank.count(s->id) != 0; });
    std::sort(members.begin(), pinnedEnd,
              [&](const api::SessionSummary* a, const api::SessionSummary* b) {
                  return rank[a->id] < rank[b->id];
              });
}

// Which slot of a rendered row band the cursor is over. The band is contiguous
// (every row is the same height, no margin between them), so the answer is a
// subtraction rather than a hit test against each row — which is what keeps
// the gesture O(1) in a folder holding thousands of rows. Mirrors the tab
// strip's compute_drop_index one pane over.
inline size_t compute_row_drop_index(float cursorY, float firstRowY,
                                     float rowH, size_t count) {
    if (count <= 1 || rowH <= 0.0f) return 0;
    const float rel = (cursorY - firstRowY) / rowH;
    long idx = static_cast<long>(std::floor(rel));
    if (idx < 0) idx = 0;
    if (idx > static_cast<long>(count) - 1) idx = static_cast<long>(count) - 1;
    return static_cast<size_t>(idx);
}

// The folder's new pinned prefix after `movedId` is dropped at `toIndex` among
// `visible` (the group's rows in the order they are currently rendered).
// Truncated to kRowOrderMax, so what gets persisted is bounded no matter how
// many rows the group has.
inline std::vector<std::string> reorder_rows(
    const std::vector<std::string>& visible, const std::string& movedId,
    size_t toIndex) {
    // A row that is not one of these leaves the order alone. Asked up front,
    // because the truncation below can stop before ever reaching it.
    if (std::find(visible.begin(), visible.end(), movedId) == visible.end())
        return visible;
    std::vector<std::string> out;
    out.reserve(std::min(visible.size(), kRowOrderMax));
    for (const auto& id : visible) {
        if (id == movedId) continue;
        if (out.size() >= kRowOrderMax - 1) break;
        out.push_back(id);
    }
    out.insert(out.begin() +
                   static_cast<long>(std::min(toIndex, out.size())),
               movedId);
    return out;
}


// What a catalog row can say to the one query grammar, before a caller
// adds what only it knows (the Space's name, unread, the message index's
// link facts). One builder, so the sidebar, a saved view and the search
// panel cannot disagree about what is:running means.
// A summary or a packed probe: the archive's rows answer from views
// into the mapped file, because building facts shouldn't be a reason
// to unpack a row nobody kept.
template <typename Row>
inline hanabi::sidebar_query::Query::Facts search_facts(const Row& s) {
    hanabi::sidebar_query::Query::Facts f;
    f.updatedAt = s.updated_at;
    f.spaceGroup = s.space_group;
    f.needsMe = needs_you(s);
    f.blocked = in_blocked_view(s);
    f.review = in_review_view(s);
    f.pinned = s.starred;
    f.archived = is_archived(s);
    f.running = s.state == api::ThreadState::Running ||
                s.state == api::ThreadState::Working;
    f.child = !s.parent_id.empty();
    f.done = s.tag == api::ThreadTag::Done ||
             s.state == api::ThreadState::Ready;
    f.attention = f.blocked ? "concerned" : f.review ? "review" : "";
    f.originWire = s.origin_application;
    f.hasChildren = s.sub_agent_count > 0;
    if constexpr (std::is_same_v<Row, api::catalog_packed::Probe>)
        f.hasNode = s.attached_nodes > 0;
    else
        f.hasNode = !s.attached_nodes.empty();
    // state: is open server vocabulary. The row's own word wins when it
    // is one of the known ones; otherwise the classified state answers,
    // in the server's spelling rather than this client's enum names.
    const auto wire_is = [&](std::string_view want) {
        if (s.status.size() != want.size()) return false;
        for (std::size_t i = 0; i < want.size(); ++i) {
            char c = s.status[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != want[i]) return false;
        }
        return true;
    };
    if (wire_is("working")) f.state = "working";
    else if (wire_is("waiting")) f.state = "waiting";
    else if (wire_is("blocked")) f.state = "blocked";
    else if (wire_is("done")) f.state = "done";
    else if (wire_is("failed")) f.state = "failed";
    else if (s.tag == api::ThreadTag::Failed) f.state = "failed";
    else if (f.running) f.state = "working";
    else if (f.blocked) f.state = "blocked";
    else if (f.review || s.state == api::ThreadState::Parked) f.state = "waiting";
    else if (f.done || f.archived) f.state = "done";
    if (f.pinned) f.sectionLabels.push_back("Pinned");
    if (f.archived && !f.pinned) f.sectionLabels.push_back("Archived");
    if (!f.archived && !f.pinned) f.sectionLabels.push_back("Recents");
    if (f.needsMe) f.sectionLabels.push_back("Needs you");
    return f;
}

}  // namespace ecs::model
