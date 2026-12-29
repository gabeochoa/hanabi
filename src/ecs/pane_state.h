#pragma once

// ---------------------------------------------------------------------------
// Per-thread pane state: the things the transcript remembers about a thread
// between frames, in ONE bounded place instead of five unbounded ones.
//
// WHAT WAS THERE. main_pane_system.h grew five function-local statics, each a
// map keyed by session id, each written on the first frame a thread is drawn
// and never erased:
//
//     static std::unordered_map<std::string, UnreadMark> s_unread;
//     static std::unordered_map<std::string, bool>  s_followMap;
//     static std::unordered_map<std::string, float> s_prevOffsetMap;
//     static std::unordered_map<std::string, float> s_lastScrollYMap;
//     static std::map<std::string, std::string>     replyDrafts;
//
// plus `AppComponent::composerHistory`, keyed identically. Each is individually
// defensible — the comments above them explain, correctly, why the state has to
// be per-session and why a single static would let split-view's two panes
// clobber each other. What none of them says is when an entry goes away, and
// the answer was never. A function-local static keyed by id and never pruned
// grows for the life of the process, one entry per thread ever opened, and
// nothing outside the function can even count them.
//
// WHY IT MATTERS LESS THAN IT LOOKS, AND STILL MATTERS. Measured on the ladder
// (util/mem_ladder.h): opening and closing threads one at a time retains about
// 950 bytes and 10 malloc blocks per thread, so a thousand threads is about a
// megabyte. That is not the freeze anyone reported. It is unbounded, it is
// invisible, and it is the class of thing that is only ever found by looking
// -- so it gets a bound and a number rather than a rewrite.
//
// WHAT THE BOUND COSTS. The store keeps the last kMaxThreads threads you
// touched, most-recently-used first, and drops the oldest past that. What a
// dropped thread forgets: its unread divider recomputes from the persisted
// last-read stamp (so the line comes back, it is not wrong, it just re-marks),
// its follow-the-bottom latch re-arms, and its scroll velocity restarts at
// zero for one frame. All three are recomputed within a frame of reopening
// and none of them is persisted today anyway.
//
// The one thing worth keeping is an unsent DRAFT, so eviction skips any entry
// holding one: the LRU walks back from the oldest until it finds an entry with
// an empty draft. A draft is only ever lost when kMaxThreads threads all have
// unsent text in them at once, which is a different app than this one.
//
// Pure and graphics-free, like transcript_cache.h and tab_model.h: no
// UIContext, no afterhours draw, so a unit test can drive it headlessly.
// ---------------------------------------------------------------------------

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../api/attachments.h"
#include "../api/draft_key.h"
#include "../api/types.h"
#include "composer_notice.h"
#include "../ui/minimap_marks.h"
#include "../ui/read_cursor.h"
#include "../ui/minimap_scrub.h"
#include "follow_latch.h"
#include "transcript_ledger.h"

namespace ecs::model {

// The last N entries whose pane state is remembered -- a thread's composer
// entry and each view's scroll entry alike, which is why this is twice the
// sixty-four threads it used to name. Still a few kilobytes, and still well
// past any session's real working set.
inline constexpr std::size_t kMaxPaneStates = 128;

// One entry is either a thread's or a view's, by the key it was touched
// with (below): the scroll fields live only in view entries, the composer
// fields only in thread entries. One bounded store for both is what keeps
// eviction a single rule -- a scroll entry holds no draft, so it is always
// the kind eviction may take.
struct PaneState {
    // The draft the notice row's command slot was last checked against, for
    // THIS composer: a change here clears a notice this pane raised. It was
    // one static for the one composer; two composers alternating drafts
    // cleared each other's notice every frame.
    std::string lastSlashDraft;
    // Only a typed slash arms the menu or dispatch. A pasted or restored
    // "/clear" is prose somebody is sending, not a command they gave.
    bool slashArmed = false;
    // The exact draft Tab put there. Return on it runs the bare verb:
    // an example nobody touched is never sent as if they meant it.
    std::string tabExample;
    // ---- The unread divider ------------------------------------------------
    // Computed ONCE per thread and held, because recomputing it every frame
    // deleted the line while the reader was looking at it.
    bool unreadComputed = false;
    std::int64_t unreadStamp = 0;  // the persisted stamp it was computed from
    std::int64_t unreadSeq = 0;
    std::size_t unreadSeen = 0;    // message count when it was computed
    std::uint64_t unreadRevision = 0;
    std::int64_t unreadLastCreatedAt = 0;
    int unreadFirst = -1;
    int unreadCount = 0;

    // ---- Follow-the-bottom ------------------------------------------------
    // The latch that decides whether this thread is pinned to its newest
    // message, and the previous-frame record it needs to tell a gesture from
    // the layout moving. Its defaults ARE the first-sight values the old maps
    // were seeded with on a miss: follow armed, no previous frame yet.
    // (follow_latch.h; the arithmetic is tested in test_follow_latch.cpp.)
    FollowMemory latch;

    bool latchSeeded = false;

    // ---- Virtualiser scroll velocity --------------------------------------
    bool haveLastScrollY = false;  // a first sight has velocity 0, not -scrollY
    float lastScrollY = 0.0f;

    // ---- Where this view's reader was -------------------------------------
    // The anchor the last built frame ended on, by message id. The scroll
    // view itself is keyed by pane index, so its offset belongs to whatever
    // thread that index showed last: a tab switch handed the returning
    // thread the outgoing one's pixels, and a split added beside a
    // Multiplex shifted every cell onto its neighbour's scroll view. This is
    // what a view seeds from when the pane finds a different entity or a
    // different thread than it last built.
    Anchor parkedAnchor;
    bool haveParkedAnchor = false;

    // ---- The minimap drag -------------------------------------------------
    // A press-drag-release along the rail outlives the frame it started in and
    // the rail is rebuilt every frame, so the gesture parks here. Per thread
    // rather than one global, for the same reason the follow-latch is: two
    // panes in split-view each have a rail and only one of them is being
    // dragged.
    hanabi::minimap::DragState minimapDrag;
    std::shared_ptr<const std::vector<hanabi::minimap::Slot>> minimapSlots;
    float minimapTotalH = -1.0f;
    float minimapRailH = -1.0f;
    float minimapLeadH = -1.0f;

    // ---- The composer -----------------------------------------------------
    // This thread's half-typed reply, restored from the crash-safe local draft
    // store, and the Up/Down history walk over what has been sent from it.
    std::string replyDraft;
    bool replyDraftLoaded = false;
    std::string persistedReplyDraft;
    std::vector<std::string> sent;   // oldest first
    std::size_t walkIndex = 0;       // steps back from the live draft
    std::string stashedDraft;        // the draft the walk started from
    std::uint64_t editingQueued = 0; // the queued message this composer is rewriting (0 = none)
    std::vector<api::Attachment> attachments;
    std::vector<api::Attachment> persistedAttachments;
    std::string attachmentNotice;
    // A prompt link's provenance for this draft, and the model it
    // staged. Both belong to this composer alone: a link can't move a
    // standing preference or retune a thread it didn't aim at. The
    // model persists with the draft; a model the person picks in the
    // panel afterwards replaces it.
    std::string linkNotice;
    std::string linkModel;
    std::string persistedLinkModel;
    // This composer's one notice row, rebuilt each frame from its four
    // sources (ecs/composer_notice.h). Per pane+thread, because a complaint
    // about THIS thread's send must not follow the reader to another tab.
    model::ComposerNotices notices;
    // The outbox keeps retrying whether or not the reader wants to hear about
    // it, so its slot needs somewhere to remember a dismissal; the other three
    // slots are cleared at their source.
    bool outboxNoticeDismissed = false;
    // Secrets the composer took out of this draft, by label only. The
    // values aren't kept anywhere; the labels stand on a chip and hold
    // the send until the reader removes the chip, so the rest of a
    // message can't go out before they know a key was in it. In memory
    // only: a restart restores the cleaned draft, and the key it once
    // carried is already gone from it.
    std::vector<std::string> heldSecrets;
    // The cleaned draft the guard last looked at, so an unchanged
    // paste of a long log isn't rescanned every frame.
    std::string secretScanned;
    bool secretScanDone = false;
    float attachmentLayoutHeight = 0.0f;
    int attachmentLayoutGrace = 0;

    std::string copiedMessageKey;
    std::chrono::steady_clock::time_point copiedMessageAt{};
    std::string retriedMessageKey;
    std::chrono::steady_clock::time_point retriedMessageAt{};
    std::string focusedMessageActionKey;

    bool worth_keeping() const {
        return !replyDraft.empty() || !attachments.empty() ||
               !heldSecrets.empty();
    }
};

inline api::OutgoingMessage snapshot_outgoing(
    PaneState& state, std::string text, api::OutgoingTarget target,
    bool supportsAttachments) {
    std::vector<api::Attachment> files;
    if (supportsAttachments) {
        files = state.attachments;
    } else if (!state.attachments.empty()) {
        state.attachmentNotice =
            "Text sent; files stayed here because this backend cannot upload them.";
    }
    const bool kickoff = target.session_id.empty();
    api::OutgoingMessage message = api::attachments::outgoing(
        std::move(text), std::move(files), std::move(target));
    // A staged link model rides a create only, and only because the
    // person pressed Send: request_kickoff fills a default into an
    // empty knob, so naming it here is what makes this draft's choice
    // win without writing any preference.
    if (kickoff && !state.linkModel.empty())
        message.launch.model = state.linkModel;
    if (!message.attachments.empty()) message.auto_retry = false;
    return message;
}

template <typename Message>
bool is_unread(const Message& m, std::int64_t lastRead, std::int64_t readSeq) {
    // Your own words are never news to you. The cursor can sit
    // before a reply sent from another window, and the divider
    // used to land on that reply and count it; the first thing
    // you haven't seen is whatever answered it.
    if constexpr (requires { m.role; }) {
        if (m.role == api::Role::User) return false;
    }
    if constexpr (requires { m.id; }) {
        if (readSeq > 0) {
            const std::int64_t seq = hanabi::read_cursor::seq_of(m.id);
            if (seq > 0) return seq > readSeq;
        }
    }
    return m.created_at > lastRead;
}

template <typename Messages>
void update_unread(PaneState& state, const Messages& messages,
                   std::int64_t lastRead,
                   const TranscriptMutation& mutation,
                   std::int64_t readSeq = 0) {
    const std::size_t size = messages.size();
    bool recompute = !state.unreadComputed || lastRead != state.unreadStamp ||
                     readSeq != state.unreadSeq || size < state.unreadSeen;
    const bool mutationChanged = mutation.revision != state.unreadRevision;
    const bool updatedAppendedTail =
        mutationChanged && mutation.kind == TranscriptMutationKind::Update &&
        size > state.unreadSeen && mutation.first < size &&
        mutation.first + mutation.count >= size;
    if (mutationChanged && !recompute) {
        if ((mutation.base_revision != state.unreadRevision &&
             !updatedAppendedTail) ||
            mutation.kind == TranscriptMutationKind::Reset ||
            mutation.kind == TranscriptMutationKind::Prepend) {
            recompute = true;
        } else if (mutation.kind == TranscriptMutationKind::Update &&
                   !updatedAppendedTail) {
            const bool onlyLast = mutation.count == 1 && size != 0 &&
                                  mutation.first + 1 == size;
            if (!onlyLast || messages.back().created_at !=
                                 state.unreadLastCreatedAt)
                recompute = true;
        }
    }

    if (recompute) {
        state.unreadComputed = true;
        state.unreadStamp = lastRead;
        state.unreadSeq = readSeq;
        state.unreadFirst = -1;
        state.unreadCount = 0;
        if (lastRead > 0 || readSeq > 0) {
            for (std::size_t i = 0; i < size; ++i) {
                if (!is_unread(messages[i], lastRead, readSeq)) continue;
                if (state.unreadFirst < 0)
                    state.unreadFirst = static_cast<int>(i);
                ++state.unreadCount;
            }
        }
        if (state.unreadFirst == 0 &&
            state.unreadCount == static_cast<int>(size))
            state.unreadFirst = -1;
    } else if (mutationChanged && state.unreadFirst >= 0 &&
               (mutation.kind == TranscriptMutationKind::Append ||
                updatedAppendedTail)) {
        const std::size_t first =
            updatedAppendedTail ? state.unreadSeen
                                : std::min(mutation.first, size);
        for (std::size_t i = first; i < size; ++i) {
            if (!is_unread(messages[i], lastRead, readSeq)) continue;
            if (state.unreadFirst < 0)
                state.unreadFirst = static_cast<int>(i);
            ++state.unreadCount;
        }
    }

    state.unreadSeen = size;
    state.unreadRevision = mutation.revision;
    state.unreadLastCreatedAt = size == 0 ? 0 : messages.back().created_at;
}

// Two keys, because a thread and a view of it aren't the same thing.
//
// `pane_key` is the THREAD's: the draft, its attachments and history, the
// copied/retried feedback. A tab is unique in the normal UI, so that state
// follows the thread when a split or a move gives it another pane, and the
// composer lane depends on it staying that way. Pseudo-ids are the
// exception -- a kickoff draft belongs to the pane offering it.
//
// `transcript_view_key` is one VIEW's: the layout ledger, the render cache,
// the unread mark, the follow latch, the minimap drag.
// An imported layout may set `settings.duplicates`, and then one session
// really does sit in two panes. Keyed by thread, those panes anchored
// against each other's column width, took turns resetting one ledger with
// their independent mutation revisions, stepped one latch twice a frame
// with two offsets, and armed or cleared one minimap press depending on
// render order. The comment this replaces described that bug as prevented;
// the key underneath it ignored the pane for every real thread.
//
// The strip's node id names the view, not the pane index, because a cell
// keeps its strip when a top-level split shifts its index. The index is only
// the fallback for a pane no layout has materialised yet.
inline std::string pane_key(int paneIndex, const std::string& id) {
    if (!api::draft_key::is_pseudo(id)) return api::draft_key::thread_key(id);
    std::string k = std::to_string(paneIndex < 0 ? 0 : paneIndex);
    k.reserve(k.size() + id.size() + 1);
    k.push_back('\x1f');
    k.append(id);
    return k;
}

inline std::string transcript_view_key(const std::string& layoutTabs,
                                       int paneIndex, const std::string& id) {
    std::string k = layoutTabs.empty()
                        ? "view\x1findex\x1f" +
                              std::to_string(paneIndex < 0 ? 0 : paneIndex)
                        : "view\x1fstrip\x1f" + layoutTabs;
    k.push_back('\x1f');
    k.append(id);
    return k;
}

// The sub-agent rollup's disclosure, per view. Fold state is otherwise a
// fact about a message and rightly shared, but the rollup sits above the
// rows: one global flag meant expanding it in one pane moved scrolled-up
// readers in every other pane, duplicates included.
inline std::string subagent_rollup_key(const std::string& layoutTabs,
                                       int paneIndex, const std::string& id) {
    return transcript_view_key(layoutTabs, paneIndex, id) + "\x1f__subagents__";
}
inline bool is_subagent_rollup_key(const std::string& key) {
    const std::string suffix = "\x1f__subagents__";
    return key.size() >= suffix.size() &&
           key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Whether a scroll view's offset can be trusted for the thread about to be
// built into it. Either half moving makes it foreign: the same entity
// showing another thread is a tab switch, and the same thread in another
// entity is a cell whose index shifted.
inline bool scroll_view_is_foreign(long long lastEntity,
                                   const std::string& lastThread,
                                   long long entity, const std::string& thread) {
    return lastEntity != entity || lastThread != thread;
}

inline std::string persisted_reply_key(int paneIndex, const std::string& id) {
    return "reply:" + pane_key(paneIndex, id);
}

class PaneStateStore {
  public:
    // This thread's state, creating it if new and marking it most-recently
    // used. The reference is stable until the next call that inserts.
    PaneState& touch(const std::string& id) {
        auto it = map_.find(id);
        if (it != map_.end()) {
            promote(it);
            return it->second.state;
        }
        if (map_.size() >= kMaxPaneStates) evict_lru();
        order_.push_front(id);
        Entry e;
        e.pos = order_.begin();
        auto [ins, ok] = map_.emplace(id, std::move(e));
        (void)ok;
        return ins->second.state;
    }

    // Read without disturbing recency (tests, introspection).
    const PaneState* peek(const std::string& id) const {
        auto it = map_.find(id);
        return it == map_.end() ? nullptr : &it->second.state;
    }

    void forget(const std::string& id) {
        auto it = map_.find(id);
        if (it == map_.end()) return;
        order_.erase(it->second.pos);
        map_.erase(it);
    }

    std::size_t size() const { return map_.size(); }
    void clear() {
        map_.clear();
        order_.clear();
    }

    // Ids, most-recently-used first (tests / introspection).
    const std::list<std::string>& order() const { return order_; }

    // How many held entries carry an unsent draft — the ones eviction refuses
    // to take. If this ever reaches kMaxPaneStates the store stops bounding,
    // which is the honest failure mode and worth being able to assert on.
    std::size_t drafts() const {
        std::size_t n = 0;
        for (const auto& kv : map_)
            if (kv.second.state.worth_keeping()) ++n;
        return n;
    }

  private:
    struct Entry {
        PaneState state;
        std::list<std::string>::iterator pos;
    };

    void promote(std::unordered_map<std::string, Entry>::iterator it) {
        // Splice, don't erase and reinsert: every touch of a pane used to
        // free and reallocate its list node and copy its key.
        if (it->second.pos != order_.begin())
            order_.splice(order_.begin(), order_, it->second.pos);
    }

    // Drop the oldest entry that is not holding an unsent draft. Walking back
    // rather than taking order_.back() unconditionally is the whole difference
    // between a bound that costs nothing and one that eats your typing.
    void evict_lru() {
        for (auto rit = order_.rbegin(); rit != order_.rend(); ++rit) {
            auto found = map_.find(*rit);
            if (found == map_.end()) continue;
            if (found->second.state.worth_keeping()) continue;
            order_.erase(std::next(rit).base());
            map_.erase(found);
            return;
        }
        // Every entry holds a draft. Keep them all: a bound is not worth
        // silently deleting what someone typed.
    }

    std::unordered_map<std::string, Entry> map_;
    std::list<std::string> order_;  // MRU front ... LRU back
};

// The one instance. A singleton for the same reason the statics it replaces
// were statics: the transcript is rebuilt from scratch every frame, so the
// state that has to survive a frame cannot live in the widget tree.
inline PaneStateStore& pane_states() {
    static PaneStateStore store;
    return store;
}

}  // namespace ecs::model
