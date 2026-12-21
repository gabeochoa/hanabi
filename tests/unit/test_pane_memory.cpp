// What the two per-thread caches keep, and what they refuse to keep.
//
// Both are pure headers with no graphics and no app state, so the behaviour
// that used to be a comment ("bounded by clearing when the open thread
// changes") can be an assertion instead. Both assertions here were written
// against the OLD code first and both failed:
//
//   pane_state.h did not exist -- the state was five function-local statics in
//   main_pane_system.h that no test could reach, let alone count.
//
//   transcript_render_cache.h cleared its whole map whenever it was handed a
//   different thread id, so the split-view case below measured everything
//   twice per frame, forever.

#include <algorithm>
#include <cstdio>
#include <limits>
#include <string>

#include "../../src/ecs/pane_state.h"
#include "../../src/ecs/transcript_render_cache.h"
#include "../../src/ui/md_spans.h"
#include "../../src/util/wrap_count.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

// --- the pane-state store is bounded, and never at the cost of typing -------
static void test_pane_state_is_bounded() {
    std::printf("test_pane_state_is_bounded\n");
    ecs::model::PaneStateStore store;

    for (int i = 0; i < 500; ++i) store.touch("thread-" + std::to_string(i));
    CHECK(store.size() == ecs::model::kMaxPaneStates);
    // The recently touched survive; the oldest are gone.
    CHECK(store.peek("thread-499") != nullptr);
    CHECK(store.peek("thread-0") == nullptr);

    // Defaults are the first-sight values the five maps used to be seeded
    // with on a miss -- follow armed, no previous offset, velocity unknown.
    const ecs::model::PaneState* fresh = store.peek("thread-499");
    CHECK(fresh != nullptr && fresh->latch.follow);
    CHECK(fresh != nullptr && fresh->latch.prevOffset == -1.0f);
    CHECK(fresh != nullptr && !fresh->haveLastScrollY);
    CHECK(fresh != nullptr && !fresh->unreadComputed);
}

static void test_a_draft_is_never_evicted() {
    std::printf("test_a_draft_is_never_evicted\n");
    ecs::model::PaneStateStore store;

    // Type something into one thread, then visit hundreds of others -- which
    // is a person who left a half-written reply and went to look at the rest
    // of their board.
    store.touch("has-a-draft").replyDraft = "the half-typed reply";
    for (int i = 0; i < 500; ++i) store.touch("other-" + std::to_string(i));

    CHECK(store.size() == ecs::model::kMaxPaneStates);
    CHECK(store.drafts() == 1);
    const ecs::model::PaneState* kept = store.peek("has-a-draft");
    CHECK(kept != nullptr);
    CHECK(kept != nullptr && kept->replyDraft == "the half-typed reply");

    // Once it is sent (the draft cleared), it is ordinary again and the very
    // next round of visits may drop it.
    store.touch("has-a-draft").replyDraft.clear();
    for (int i = 500; i < 1000; ++i) store.touch("other-" + std::to_string(i));
    CHECK(store.drafts() == 0);
    CHECK(store.size() == ecs::model::kMaxPaneStates);
}

// --- the render cache survives a second pane --------------------------------
//
// Split view renders two transcripts in ONE frame by swapping openSession
// around a second render_transcript call, so the cache is handed A, then B,
// then A again next frame. Against the old single-thread cache the second
// get() below returned nullptr every time.
static void test_render_cache_holds_both_panes() {
    std::printf("test_render_cache_holds_both_panes\n");
    ecs::model::TranscriptRenderCache cache;

    ecs::model::MsgRender a;
    a.body = "left pane message";
    a.line_count = 3;
    a.height = 42.0f;
    a.wrap_w = 500.0f;
    ecs::model::MsgRender b = a;
    b.body = "right pane message";
    b.height = 64.0f;

    // Frame 1: left pane measures, then the right pane measures.
    cache.reset_for_thread("left-thread");
    cache.put("m1", a.body, a);
    cache.reset_for_thread("right-thread");
    cache.put("m1", b.body, b);

    // Frame 2: the left pane comes round again and must NOT have to re-measure.
    cache.reset_for_thread("left-thread");
    const ecs::model::MsgRender* hit = cache.get("m1", 500.0f, 500.0f - 10.0f, "left pane message");
    CHECK(hit != nullptr);
    CHECK(hit != nullptr && hit->body == "left pane message");
    CHECK(hit != nullptr && hit->height == 42.0f);

    // And the right pane's own measurement is still its own.
    cache.reset_for_thread("right-thread");
    const ecs::model::MsgRender* other = cache.get("m1", 500.0f, 500.0f - 10.0f, "right pane message");
    CHECK(other != nullptr && other->body == "right pane message");

    CHECK(cache.threads() == 2);
    CHECK(cache.total_size() == 2);

    // A width change is still a miss -- a resize has to re-measure -- for an
    // entry that WRAPPED at its width (unwrapped == false, the default).
    CHECK(cache.get("m1", 501.0f, 501.0f - 10.0f, "right pane message") == nullptr);
}

// An entry that did not wrap at its width is good at every width whose wrap
// width still holds its widest hard line, and at no narrower one -- so a
// resize drag over a message that fits is a hit per frame, not a re-measure.
static void test_an_unwrapped_entry_serves_every_wider_width() {
    std::printf("test_an_unwrapped_entry_serves_every_wider_width\n");
    ecs::model::TranscriptRenderCache cache;
    cache.reset_for_thread("pane/thread");
    ecs::model::MsgRender r;
    r.body = "short";
    r.wrap_w = 500.0f;
    r.height = 24.0f;
    r.natural_advance = 120.0f;   // the widest hard line, at the body font
    r.unwrapped = true;           // 500 - 10 >= 120
    // What the counter's probes recorded: the widest line fit, nothing
    // overflowed -- good at every wrap width from 120 up.
    r.fit_lo = 120.0f;
    r.fit_hi = std::numeric_limits<float>::infinity();
    cache.put("m1", "short", r);

    // Wider, and narrower-but-still-fits: the same entry.
    CHECK(cache.get("m1", 900.0f, 890.0f, "short") == &cache.get("m1", 500.0f, 490.0f, "short")[0]);
    CHECK(cache.get("m1", 131.0f, 121.0f, "short") != nullptr);
    CHECK(cache.get("m1", 130.0f, 120.0f, "short") != nullptr);  // exactly fits
    CHECK(cache.natural() == 3);
    // One wrap width too narrow for the widest line: a real miss.
    CHECK(cache.get("m1", 129.0f, 119.0f, "short") == nullptr);
    CHECK(cache.stale() == 1);

    // An entry nobody recorded an interval for never travels.
    ecs::model::MsgRender wrapped;
    wrapped.body = "a long paragraph";
    wrapped.wrap_w = 500.0f;
    wrapped.height = 96.0f;
    wrapped.natural_advance = 2000.0f;
    wrapped.unwrapped = false;
    cache.put("m2", "a long paragraph", wrapped);
    CHECK(cache.get("m2", 900.0f, 890.0f, "a long paragraph") == nullptr);
    CHECK(cache.get("m2", 501.0f, 491.0f, "a long paragraph") == nullptr);
    CHECK(cache.get("m2", 500.0f, 490.0f, "a long paragraph") != nullptr);

    // The hug rule: same shape, the answer capped at the new max width.
    cache.put_hug("m1|hug", "short", 600.0f, 132.0f, true, 120.0f, 132.0f);
    const auto atNine = cache.hug("m1|hug", 900.0f, 890.0f, "short");
    CHECK(atNine.has_value() && atNine->text_w == 132.0f);
    const auto atNarrow = cache.hug("m1|hug", 131.0f, 121.0f, "short");
    CHECK(atNarrow.has_value() && atNarrow->text_w == 131.0f);
    CHECK(!cache.hug("m1|hug", 129.0f, 119.0f, "short").has_value());
}

// The natural advance of a RICH body must cover the RAW widest line, not only
// the visible one. line_count is count_lines over the raw body (markers
// kept), so at a wrap width where "bold text" fits but "**bold text**" does
// not, the raw count is one line more than the hard count -- and an entry
// marked unwrapped by the visible measure alone would serve that stale count
// at every wider width, folding a 40-line message the direct count would not.
// Same counter and same span parser measured() is built on, a uniform metric
// so the numbers are exact; the max of the two passes is the width from which
// the raw count is the hard count everywhere.
static float uniform_advance(const std::string& s) {
    return static_cast<float>(s.size()) * 7.0f;
}
static void test_a_rich_natural_advance_covers_the_raw_line() {
    std::printf("test_a_rich_natural_advance_covers_the_raw_line\n");
    std::string body;
    for (int i = 0; i < 39; ++i) body += "line\n";
    body += "**bold text**";
    const int hardLines = 40;

    float visibleWidest = 0.0f, rawWidest = 0.0f;
    std::size_t start = 0;
    while (start <= body.size()) {
        const std::size_t nl = body.find('\n', start);
        const std::size_t end = nl == std::string::npos ? body.size() : nl;
        const std::string raw = body.substr(start, end - start);
        rawWidest = std::max(rawWidest, uniform_advance(raw));
        visibleWidest = std::max(
            visibleWidest,
            uniform_advance(hanabi::md::inline_spans(raw, hanabi::md::Palette{}).visible));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    CHECK(visibleWidest == 63.0f);
    CHECK(rawWidest == 91.0f);

    // Visible alone: a width the visible rule accepts where the raw count is
    // already stale.
    const float between = 70.0f;
    CHECK(between >= visibleWidest && between < rawWidest);
    CHECK(hanabi::text::wrapped_line_count(body, between, uniform_advance) == hardLines + 1);

    // The max of both passes: the hard count there and at every wider width.
    const float natural = std::max(visibleWidest, rawWidest);
    CHECK(hanabi::text::wrapped_line_count(body, natural, uniform_advance) == hardLines);
    CHECK(hanabi::text::wrapped_line_count(body, natural + 1.0f, uniform_advance) == hardLines);
    CHECK(hanabi::text::wrapped_line_count(body, 1000.0f, uniform_advance) == hardLines);
    // And one short of it is not.
    CHECK(hanabi::text::wrapped_line_count(body, natural - 1.0f, uniform_advance) == hardLines + 1);
}

// A message that WRAPS is exact at every wrap width where none of its breaks
// would move -- the half-open interval its counter's probes recorded -- and
// at no other. Both ends bite: the lower bound is a fitting probe (held), the
// upper bound is an overflowing one (not held).
static void test_a_wrapped_entry_serves_its_interval() {
    std::printf("test_a_wrapped_entry_serves_its_interval\n");
    ecs::model::TranscriptRenderCache cache;
    cache.reset_for_thread("pane/thread");
    // textW is the label width; the wrap width the counter compares against
    // is textW less the inset (10 here, as text_wrap_width takes off).
    ecs::model::MsgRender r;
    r.body = "a paragraph that wraps twice at this width";
    r.wrap_w = 310.0f;
    r.line_count = 3;
    r.height = 72.0f;
    r.natural_advance = 700.0f;
    r.unwrapped = false;
    r.fit_lo = 281.5f;   // the widest line that fit
    r.fit_hi = 312.25f;  // the narrowest line-plus-next-word that did not
    const ecs::model::MsgRender* put = &cache.put("m1", r.body, r);

    // Its own width, exactly: the width slot, not the interval.
    CHECK(cache.get("m1", 310.0f, 300.0f, r.body) == put);
    CHECK(cache.natural() == 0);
    // Inside the interval, the fit bound held and the overflow bound not.
    CHECK(cache.get("m1", 291.5f, 281.5f, r.body) == put);
    CHECK(cache.get("m1", 322.0f, 312.0f, r.body) == put);
    CHECK(cache.get("m1", 300.0f, 290.0f, r.body) == put);
    CHECK(cache.natural() == 3);
    // At the overflow bound and below the fit bound: a break would move.
    CHECK(cache.get("m1", 322.25f, 312.25f, r.body) == nullptr);
    CHECK(cache.get("m1", 291.0f, 281.0f, r.body) == nullptr);
    CHECK(cache.get("m1", 900.0f, 890.0f, r.body) == nullptr);
    CHECK(cache.stale() == 3);
    CHECK(cache.natural() == 3);

    // The next width's entry carries its own interval; the pair serves
    // whichever holds, and a width neither holds is still a miss.
    ecs::model::MsgRender r2 = r;
    r2.wrap_w = 340.0f;
    r2.line_count = 2;
    r2.height = 48.0f;
    r2.fit_lo = 312.25f;
    r2.fit_hi = 340.0f;
    cache.put("m1", r.body, r2);
    const auto* atBound = cache.get("m1", 322.25f, 312.25f, r.body);
    CHECK(atBound != nullptr && atBound->line_count == 2);
    const auto* below = cache.get("m1", 300.0f, 290.0f, r.body);
    CHECK(below != nullptr && below->line_count == 3);
    CHECK(cache.get("m1", 350.0f, 340.0f, r.body) == nullptr);
    CHECK(cache.stale() == 4);

    // A changed source drops the interval with the rest of the entry.
    CHECK(cache.get("m1", 300.0f, 290.0f, "edited") == nullptr);
    CHECK(cache.changed() == 1);
}

static void test_render_cache_is_still_bounded() {
    std::printf("test_render_cache_is_still_bounded\n");
    ecs::model::TranscriptRenderCache cache;
    ecs::model::MsgRender r;
    r.wrap_w = 500.0f;

    // Cycling through many threads must not accumulate a map per thread: that
    // is what the old clear-on-change was protecting against and the bound has
    // to keep protecting against it.
    for (int i = 0; i < 200; ++i) {
        cache.reset_for_thread("t" + std::to_string(i));
        cache.put("m1", "source-1", r);
        cache.put("m2", "source-2", r);
    }
    CHECK(cache.threads() == ecs::model::TranscriptRenderCache::kMinThreads);
    CHECK(cache.total_size() ==
          2 * ecs::model::TranscriptRenderCache::kMinThreads);
}

// --- a thread keeps what is typed into it wherever its pane is --------------
//
// A thread is in one pane at a time (a tab is unique), so the state is keyed
// by the thread and follows it when Split Right or Move Pane gives it a
// different pane: the draft, the attachments, the follow latch and the
// scroll velocity are the thread's, and two threads in two panes never share
// them.
static void test_a_thread_keeps_its_state_in_any_pane_and_two_threads_do_not_share() {
    std::printf("test_a_thread_keeps_its_state_in_any_pane_and_two_threads_do_not_share\n");
    ecs::model::PaneStateStore store;

    ecs::model::PaneState& left = store.touch(ecs::model::pane_key(0, "thread-a"));
    ecs::model::PaneState& right = store.touch(ecs::model::pane_key(1, "thread-b"));

    left.replyDraft = "typed on the left";
    left.attachments.push_back(
        api::Attachment{"/tmp/left.pdf", "left.pdf", "application/pdf", "", 10});
    left.latch.follow = false;          // the reader scrolled the left pane up
    left.lastScrollY = 900.0f;
    left.haveLastScrollY = true;

    left.copiedMessageKey = "same-message";
    left.copiedMessageAt = std::chrono::steady_clock::now();
    left.retriedMessageKey = "same-message";
    left.retriedMessageAt = std::chrono::steady_clock::now();
    left.focusedMessageActionKey = "same-message";

    CHECK(left.replyDraft == "typed on the left");
    CHECK(right.replyDraft.empty());
    CHECK(left.attachments.size() == 1);
    CHECK(left.attachments[0].name == "left.pdf");
    CHECK(right.attachments.empty());
    CHECK(left.copiedMessageKey == "same-message");
    CHECK(right.copiedMessageKey.empty());
    CHECK(left.retriedMessageKey == "same-message");
    CHECK(right.retriedMessageKey.empty());
    CHECK(left.focusedMessageActionKey == "same-message");
    CHECK(right.focusedMessageActionKey.empty());
    CHECK(right.latch.follow);          // the right pane is still pinned to the end
    CHECK(!right.haveLastScrollY);
    CHECK(store.size() == 2);

    // Moving thread-a to pane 1 finds the same entry, not a third.
    CHECK(&store.touch(ecs::model::pane_key(1, "thread-a")) == &left);
    CHECK(&store.touch(ecs::model::pane_key(1, "thread-b")) == &right);
    CHECK(store.size() == 2);
    CHECK(store.drafts() == 1);
}

// --- two panes, two threads, two WIDTHS --------------------------------------
//
// The measurements are keyed by width, and a user bubble is measured at two
// widths (see WidthPair: the maximum text width, then the hugged width that
// falls out of it). Two threads in two panes at two different pane widths --
// which is any split whose divider is not exactly centred -- is four widths
// across two threads, and each thread's pair holds its own two, so nothing
// is evicted after the cold misses.
static void test_two_panes_at_two_widths_do_not_thrash() {
    std::printf("test_two_panes_at_two_widths_do_not_thrash\n");
    ecs::model::TranscriptRenderCache cache;
    const std::string leftId = "one-long-thread";
    const std::string rightId = "another-long-thread";
    // The left pane is wider than the right: the divider is off centre.
    const float leftMax = 630.0f, leftHug = 458.0f;
    const float rightMax = 420.0f, rightHug = 305.0f;

    const auto measure = [&](const std::string& key, float w) {
        if (cache.get(key, w, w - 10.0f, "same source") != nullptr) return;
        ecs::model::MsgRender r;
        r.wrap_w = w;
        r.height = w * 0.1f;
        cache.put(key, "same source", r);
    };

    for (int frame = 0; frame < 10; ++frame) {
        // The left pane's two passes over the one user bubble...
        cache.reset_for_thread(ecs::model::pane_key(0, leftId));
        measure("m1", leftMax);
        measure("m1", leftHug);
        // ...then the right pane's two, in the same frame.
        cache.reset_for_thread(ecs::model::pane_key(1, rightId));
        measure("m1", rightMax);
        measure("m1", rightHug);
    }

    // Four cold misses -- one per (thread, width) -- and not one more.
    const std::size_t cold = 4;
    CHECK(cache.absent() + cache.stale() == cold);
    CHECK(cache.threads() == 2);
}

static void test_same_id_content_change_invalidates_geometry() {
    std::printf("test_same_id_content_change_invalidates_geometry\n");
    ecs::model::TranscriptRenderCache cache;
    cache.reset_for_thread("pane/thread");
    ecs::model::MsgRender old;
    old.body = "old";
    old.wrap_w = 500.0f;
    old.height = 20.0f;
    cache.put("same-id|r", "old", old);
    cache.put_hug("same-id|hug", "old", 600.0f, 300.0f, false, -1.0f, 0.0f);

    CHECK(cache.get("same-id|r", 500.0f, 500.0f - 10.0f, "new content") == nullptr);
    CHECK(!cache.hug("same-id|hug", 600.0f, 590.0f, "new content").has_value());

    ecs::model::MsgRender fresh = old;
    fresh.body = "new content";
    fresh.height = 40.0f;
    cache.put("same-id|r", "new content", fresh);
    const auto* hit = cache.get("same-id|r", 500.0f, 500.0f - 10.0f, "new content");
    CHECK(hit != nullptr && hit->height == 40.0f);
    CHECK(cache.changed() == 1);
}

static void test_unread_follows_the_read_seq_when_ids_are_seqs() {
    std::printf("test_unread_follows_the_read_seq_when_ids_are_seqs\n");
    struct S { std::string id; std::int64_t created_at; };
    std::vector<S> messages{{"1", 10}, {"2", 20}, {"3", 20}, {"4", 5}};
    ecs::model::PaneState state;
    ecs::model::TranscriptMutation mutation;
    ecs::model::update_unread(state, messages, 20, mutation, 2);
    CHECK(state.unreadFirst == 2);
    CHECK(state.unreadCount == 2);
    ecs::model::update_unread(state, messages, 20, mutation, 4);
    CHECK(state.unreadFirst == -1);
    CHECK(state.unreadCount == 0);
    // Your own reply after the cursor isn't news: the answer to it
    // is the first unread row, and a thread ending on your words
    // has no divider at all.
    std::vector<api::Message> own{
        {"1", api::Role::User, "q", 10, ""},
        {"2", api::Role::Assistant, "a", 20, ""},
        {"3", api::Role::User, "sent elsewhere", 30, ""},
        {"4", api::Role::Assistant, "the answer", 40, ""}};
    ecs::model::PaneState ownState;
    ecs::model::update_unread(ownState, own, 20, mutation, 2);
    CHECK(ownState.unreadFirst == 3);
    CHECK(ownState.unreadCount == 1);
    own.pop_back();
    ecs::model::PaneState tailState;
    ecs::model::update_unread(tailState, own, 20, mutation, 2);
    CHECK(tailState.unreadFirst == -1);
    CHECK(tailState.unreadCount == 0);
    std::vector<S> mixed{{"m1", 10}, {"m2", 30}};
    ecs::model::PaneState other;
    ecs::model::update_unread(other, mixed, 20, mutation, 7);
    CHECK(other.unreadFirst == 1);
    CHECK(other.unreadCount == 1);
}

static void test_unread_tracks_append_prepend_and_replace() {
    std::printf("test_unread_tracks_append_prepend_and_replace\n");
    struct M { std::int64_t created_at; };
    std::vector<M> messages{{10}, {20}, {30}};
    ecs::model::PaneState state;
    ecs::model::TranscriptMutation mutation;
    ecs::model::update_unread(state, messages, 15, mutation);
    CHECK(state.unreadFirst == 1);
    CHECK(state.unreadCount == 2);

    messages.push_back({40});
    mutation = {0, 1, ecs::model::TranscriptMutationKind::Append, 3, 1};
    ecs::model::update_unread(state, messages, 15, mutation);
    CHECK(state.unreadFirst == 1);
    CHECK(state.unreadCount == 3);

    messages.insert(messages.begin(), M{5});
    mutation = {1, 2, ecs::model::TranscriptMutationKind::Prepend, 0, 1};
    ecs::model::update_unread(state, messages, 15, mutation);
    CHECK(state.unreadFirst == 2);
    CHECK(state.unreadCount == 3);

    messages = {{1}, {2}, {3}, {4}, {5}};
    mutation = {2, 3, ecs::model::TranscriptMutationKind::Reset, 0, 5};
    ecs::model::update_unread(state, messages, 15, mutation);
    CHECK(state.unreadFirst == -1);
    CHECK(state.unreadCount == 0);

    messages.push_back({30});
    mutation = {3, 4, ecs::model::TranscriptMutationKind::Append, 5, 1};
    ecs::model::update_unread(state, messages, 15, mutation);
    CHECK(state.unreadFirst == -1);
    CHECK(state.unreadCount == 0);

    ecs::model::PaneState liveState;
    std::vector<M> live{{10}, {20}, {30}};
    ecs::model::TranscriptMutation initial;
    ecs::model::update_unread(liveState, live, 30, initial);
    live.push_back({31});
    live.push_back({32});
    ecs::model::TranscriptMutation appendThenUpdate{
        1, 2, ecs::model::TranscriptMutationKind::Update, 4, 1};
    ecs::model::update_unread(liveState, live, 30, appendThenUpdate);
    CHECK(liveState.unreadFirst == -1);
    CHECK(liveState.unreadCount == 0);
}

static void test_every_thread_of_an_n_pane_window_keeps_its_own_state() {
    std::printf("test_every_thread_of_an_n_pane_window_keeps_its_own_state\n");
    CHECK(ecs::model::pane_key(0, "t1") == ecs::model::pane_key(1, "t1"));
    CHECK(ecs::model::pane_key(0, "t1") != ecs::model::pane_key(0, "t2"));
    CHECK(ecs::model::persisted_reply_key(1, "t1") == ecs::model::persisted_reply_key(0, "t1"));
    CHECK(ecs::model::persisted_reply_key(0, "t1") == std::string("reply:t\x1ft1"));
    CHECK(ecs::model::pane_key(0, "__kickoff__") == std::string("0\x1f__kickoff__"));
    CHECK(ecs::model::pane_key(1, "__kickoff__") == std::string("1\x1f__kickoff__"));
    CHECK(ecs::model::pane_key(0, "") != ecs::model::pane_key(1, ""));
    CHECK(ecs::model::pane_key(10, "") != ecs::model::pane_key(1, "0"));
    CHECK(ecs::model::pane_key(-1, "") == ecs::model::pane_key(0, ""));
    ecs::model::PaneStateStore store;
    std::vector<ecs::model::PaneState*> states;
    for (int pane = 0; pane < 12; ++pane)
        states.push_back(&store.touch(ecs::model::pane_key(pane, "thread-" + std::to_string(pane))));
    CHECK(store.size() == 12);
    for (std::size_t a = 0; a < states.size(); ++a)
        for (std::size_t b = a + 1; b < states.size(); ++b) CHECK(states[a] != states[b]);
    for (int pane = 0; pane < 12; ++pane)
        states.push_back(&store.touch(ecs::model::pane_key(pane, "__kickoff__")));
    CHECK(store.size() == 24);
}

// A grid of transcripts is one working set, not a split that keeps missing.
// Four flat slots meant the fifth visible thread evicted the first on every
// frame, and the cycle then evicted all the others in turn.
static void test_the_render_cache_holds_every_visible_pane() {
    std::printf("test_the_render_cache_holds_every_visible_pane\n");
    ecs::model::TranscriptRenderCache cache;
    constexpr std::size_t kPanes = 6;
    for (int frame = 0; frame < 5; ++frame)
        for (std::size_t pane = 0; pane < kPanes; ++pane) {
            cache.reset_for_thread("thread-" + std::to_string(pane), kPanes);
            if (frame == 0) {
                ecs::model::MsgRender r;
                r.body = "pane " + std::to_string(pane);
                r.wrap_w = 500.0f;
                r.height = 40.0f + static_cast<float>(pane);
                cache.put("m1", r.body, r);
            } else {
                const auto* hit = cache.get(
                    "m1", 500.0f, 490.0f, "pane " + std::to_string(pane));
                CHECK(hit != nullptr &&
                      hit->height == 40.0f + static_cast<float>(pane));
            }
        }
    CHECK(cache.threads() == kPanes);
    // The layout shrinks back to a split: the bound shrinks with it, and the
    // slot being measured into is never the one trimmed away.
    cache.reset_for_thread("thread-0", 2);
    CHECK(cache.threads() == ecs::model::TranscriptRenderCache::kMinThreads);
    CHECK(cache.get("m1", 500.0f, 490.0f, "pane 0") != nullptr);
}

// One session in two panes is two views and one draft. The normal UI keeps
// a tab unique, but an imported layout may allow duplicates, and the scroll
// state used to ride the thread's key: one ledger at two widths, one latch
// stepped with two offsets, one minimap drag between two rails.
static void test_two_views_of_one_session_do_not_share_scroll_state() {
    std::printf("test_two_views_of_one_session_do_not_share_scroll_state\n");
    using ecs::model::transcript_view_key;
    const std::string left = transcript_view_key("tb1", 0, "thread-a");
    const std::string right = transcript_view_key("tb2", 1, "thread-a");
    CHECK(left != right);
    // A cell keeps its strip when a split shifts its index, so it keeps its
    // view; a different thread in the same strip is a different view.
    CHECK(transcript_view_key("tb1", 5, "thread-a") == left);
    CHECK(transcript_view_key("tb1", 0, "thread-b") != left);
    // No layout yet: the index stands in, and can't collide with a strip id.
    CHECK(transcript_view_key("", 1, "thread-a") !=
          transcript_view_key("", 0, "thread-a"));
    CHECK(transcript_view_key("", 1, "thread-a") !=
          transcript_view_key("1", 1, "thread-a"));

    ecs::model::PaneStateStore store;
    auto& a = store.touch(left);
    auto& b = store.touch(right);
    a.latch.follow = false;
    a.minimapDrag.armed = true;
    a.unreadFirst = 7;
    CHECK(b.latch.follow);
    CHECK(!b.minimapDrag.armed);
    CHECK(b.unreadFirst == -1);
    // The draft is still the thread's, whichever pane typed it.
    store.touch(ecs::model::pane_key(0, "thread-a")).replyDraft = "half a reply";
    CHECK(store.touch(ecs::model::pane_key(1, "thread-a")).replyDraft ==
          "half a reply");

    // The ledger and the render cache take the same view key, so a fold
    // toggle dirties both views of the session and no other thread's.
    ecs::model::TranscriptLedgers ledgers;
    ledgers.slot(left, 2).set_slack_below(11.0f);
    ledgers.slot(right, 2).set_slack_below(22.0f);
    CHECK(ledgers.slots() == 2);
    CHECK(ledgers.slot(left, 2).slack_below() == 11.0f);
    CHECK(ledgers.slot(right, 2).slack_below() == 22.0f);
}

// A scroll view is keyed by pane index, so its offset is only this
// thread's when nothing about the pane moved. Both halves have to be
// checked: a tab switch keeps the entity and changes the thread, and a
// Multiplex cell whose index shifted keeps the thread and changes the
// entity.
static void test_a_foreign_scroll_view_is_not_trusted() {
    std::printf("test_a_foreign_scroll_view_is_not_trusted\n");
    using ecs::model::scroll_view_is_foreign;
    CHECK(!scroll_view_is_foreign(42, "thread-a", 42, "thread-a"));
    CHECK(scroll_view_is_foreign(42, "thread-a", 42, "thread-b"));
    CHECK(scroll_view_is_foreign(42, "thread-a", 43, "thread-a"));
    CHECK(scroll_view_is_foreign(-1, "", 42, "thread-a"));

    // What the view seeds from instead: its own parked row, by message id,
    // untouched by the entry another view parked for the same session.
    ecs::model::PaneStateStore store;
    const std::string left = ecs::model::transcript_view_key("tb1", 0, "thread-a");
    const std::string right = ecs::model::transcript_view_key("tb2", 1, "thread-a");
    store.touch(left).parkedAnchor = {"m100", 100, 12.0f, false};
    store.touch(left).haveParkedAnchor = true;
    store.touch(right).parkedAnchor = {"m9", 9, 0.0f, false};
    store.touch(right).haveParkedAnchor = true;
    CHECK(store.touch(left).parkedAnchor.id == "m100");
    CHECK(store.touch(left).parkedAnchor.offset == 12.0f);
    CHECK(store.touch(right).parkedAnchor.id == "m9");
    CHECK(!store.touch(ecs::model::transcript_view_key("tb1", 0, "thread-b"))
               .haveParkedAnchor);

    // The rollup above the rows is per view too: expanding it here doesn't
    // move a reader in the pane next door, duplicate or neighbour.
    using ecs::model::is_subagent_rollup_key;
    using ecs::model::subagent_rollup_key;
    CHECK(subagent_rollup_key("tb1", 0, "thread-a") !=
          subagent_rollup_key("tb2", 1, "thread-a"));
    CHECK(subagent_rollup_key("tb1", 0, "thread-a") !=
          subagent_rollup_key("tb1", 0, "thread-b"));
    CHECK(subagent_rollup_key("tb1", 5, "thread-a") ==
          subagent_rollup_key("tb1", 0, "thread-a"));
    CHECK(is_subagent_rollup_key(subagent_rollup_key("tb1", 0, "thread-a")));
    CHECK(!is_subagent_rollup_key("__subagents__"));
    CHECK(!is_subagent_rollup_key("m100"));
}

// Expanding a table changes a body's height without changing its source or
// its width, so the measurements have to go -- in both panes, since a
// duplicated session shares the table's state. The slots themselves stay,
// because the click lands mid-build and the rest of the pane still files
// its work under the thread it's drawing.
static void test_body_state_drops_every_measurement() {
    std::printf("test_body_state_drops_every_measurement\n");
    ecs::model::TranscriptRenderCache cache;
    ecs::model::MsgRender r;
    r.body = "a table";
    r.height = 100.0f;
    r.wrap_w = 500.0f;
    cache.reset_for_thread("left");
    cache.put("m1", r.body, r);
    cache.reset_for_thread("right");
    cache.put("m1", r.body, r);

    cache.invalidate_measurements();
    CHECK(cache.threads() == 2);
    CHECK(cache.total_size() == 0);
    CHECK(cache.get("m1", 500.0f, 490.0f, r.body) == nullptr);
    cache.reset_for_thread("left");
    CHECK(cache.get("m1", 500.0f, 490.0f, r.body) == nullptr);

    // The active slot still takes the new measurement.
    r.height = 316.0f;
    cache.put("m1", r.body, r);
    const ecs::model::MsgRender* hit = cache.get("m1", 500.0f, 490.0f, r.body);
    CHECK(hit != nullptr && hit->height == 316.0f);
}

int main() {
    std::printf("=== test_pane_memory ===\n");
    test_pane_state_is_bounded();
    test_a_draft_is_never_evicted();
    test_a_thread_keeps_its_state_in_any_pane_and_two_threads_do_not_share();
    test_every_thread_of_an_n_pane_window_keeps_its_own_state();
    test_render_cache_holds_both_panes();
    test_same_id_content_change_invalidates_geometry();
    test_unread_tracks_append_prepend_and_replace();
    test_unread_follows_the_read_seq_when_ids_are_seqs();
    test_two_panes_at_two_widths_do_not_thrash();
    test_an_unwrapped_entry_serves_every_wider_width();
    test_a_rich_natural_advance_covers_the_raw_line();
    test_a_wrapped_entry_serves_its_interval();
    test_render_cache_is_still_bounded();
    test_the_render_cache_holds_every_visible_pane();
    test_two_views_of_one_session_do_not_share_scroll_state();
    test_a_foreign_scroll_view_is_not_trusted();
    test_body_state_drops_every_measurement();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
