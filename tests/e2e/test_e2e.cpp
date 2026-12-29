// End-to-end / integration tests for hanabi's real app logic, exercised
// HEADLESSLY (no window, no UIContext, no graphics backend) against the
// deterministic MockClient and the real afterhours entity system.
//
// These assert the SHIPPED logic: the sidebar/main-pane/tab systems delegate
// their pure decisions to ecs::model (thread_model.h) and ecs::model
// (tab_model.h), and those exact functions are what we call here — no copies.
//
// Style mirrors tests/unit/test_api.cpp: a tiny assert-based runner, hermetic
// (no network, no env deps).

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

// afterhours ECS core only (headless-safe: no graphics backend linked).
// FMT_HEADER_ONLY so the autolayout include below (which uses fmt::format for
// its debug/overflow messages) links without the fmt library — the test build
// doesn't link libfmt (only the main app does). Must be defined before any
// afterhours header pulls in fmt.
#define FMT_HEADER_ONLY
#define AFTER_HOURS_ENTITY_HELPER
#define AFTER_HOURS_ENTITY_QUERY
#define AFTER_HOURS_SYSTEM
// clang-format off
#include <afterhours/src/ecs.h>
#include "../../src/api/mock_client.h"
#include "../../src/ecs/components.h"
#include "../../src/ecs/load_older_model.h"
#include "../../src/ecs/tab_model.h"
#include "../../src/ecs/tab_keep_flash.h"
#include "../../src/ecs/ui_clock.h"
#include "../../src/ecs/thread_model.h"
#include "../../src/ecs/transcript_cache.h"
#include "../../src/ui/find_operators.h"
#include "../../src/util/notify_events.h"
// clang-format on

#if defined(__APPLE__)
extern "C" bool macos_reduce_motion(void) { return false; }
#endif


// afterhours UI layout engine (headless: no graphics backend linked — the
// `none` backend's draw_* are no-ops, and autolayout is pure geometry). Used
// by the sidebar-scroll regression test below to assert the folder/thread list
// stacks in ONE column at any scroll position. Included via <angle-brackets> so
// it resolves through the build's `-isystem vendor/` search and its (vendored)
// warnings are treated as system-header warnings — keeping the test build's
// warning output clean (the app never edits vendor/).
#include <afterhours/src/plugins/autolayout.h>

static int g_failures = 0;
static int g_skipped = 0;
#define CHECK(cond)                                                 \
    do {                                                            \
        if (!(cond)) {                                              \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++g_failures;                                           \
        }                                                           \
    } while (0)

// Fresh entity world per test so tab/entity state does not leak between tests.
static void reset_world() {
    afterhours::EntityHelper::delete_all_entities(/*include_permanent=*/true);
}

// ---------------------------------------------------------------------------
// 1) Session list loads from the mock and is sorted newest-first; the expected
//    sample threads are present.
// ---------------------------------------------------------------------------
static void test_list_loads_sorted_and_has_samples() {
    std::printf("test_list_loads_sorted_and_has_samples\n");
    api::MockClient m;
    auto r = m.list_sessions();
    CHECK(r.ok);
    CHECK(r.value.size() >= 10);

    // Sorted strictly newest-first by updated_at.
    for (size_t i = 1; i < r.value.size(); ++i)
        CHECK(r.value[i - 1].updated_at >= r.value[i].updated_at);

    // Expected sample threads present (from the mock seed).
    bool has_t1 = false, has_t4 = false, has_t10 = false;
    for (const auto& s : r.value) {
        if (s.id == "t1") has_t1 = true;    // stickers broke (attention)
        if (s.id == "t4") has_t4 = true;    // finished, wants a read (review)
        if (s.id == "t10") has_t10 = true;  // parent, nothing to report (calm)
    }
    CHECK(has_t1);
    CHECK(has_t4);
    CHECK(has_t10);
}

// ---------------------------------------------------------------------------
// 2) Thread state model: attention / review / running / parked / archived /
//    done classify correctly, and glyph selection maps to the right shape.
// ---------------------------------------------------------------------------
static api::SessionSummary mk_sum(api::ThreadState st, api::ThreadTag tag,
                                  bool starred = false) {
    api::SessionSummary s;
    s.state = st;
    s.tag = tag;
    s.starred = starred;
    return s;
}

static void test_state_model_and_glyphs() {
    std::printf("test_state_model_and_glyphs\n");
    using namespace ecs::model;
    using api::ThreadState;
    using api::ThreadTag;

    // is_attention only true for Attention.
    CHECK(is_attention(ThreadState::Attention));
    CHECK(!is_attention(ThreadState::Ready));
    CHECK(!is_attention(ThreadState::Running));
    CHECK(!is_attention(ThreadState::Parked));
    CHECK(!is_attention(ThreadState::Archived));
    CHECK(!is_attention(ThreadState::Unknown));

    // The mock's own rows, which are a copy of the reference's twenty: each
    // of these is the row the capture draws that mark on. Asserted through
    // `status_glyph`, the one vocabulary every surface reads.
    api::MockClient mm;
    auto r = mm.list_sessions();
    CHECK(r.ok);
    using SG = StatusGlyph;
    for (const auto& s : r.value) {
        if (s.id == "t1") CHECK(status_glyph(s) == SG::Blocked);
        if (s.id == "r7") CHECK(status_glyph(s) == SG::Blocked);
        if (s.id == "r9") CHECK(status_glyph(s) == SG::Blocked);
        if (s.id == "t4") CHECK(status_glyph(s) == SG::Done);
        if (s.id == "t3") CHECK(status_glyph(s) == SG::Done);
        if (s.id == "r5") CHECK(status_glyph(s) == SG::Running);
        // A live run like any other, NOT de-emphasized for its title's shape.
        if (s.id == "t9") CHECK(status_glyph(s) == SG::Running);
        if (s.id == "t6") CHECK(status_glyph(s) == SG::Running);
        if (s.id == "t10") CHECK(status_glyph(s) == SG::Idle);
        if (s.id == "r11") CHECK(status_glyph(s) == SG::Idle);
    }
}

// ---------------------------------------------------------------------------
// 3) Smart-view filtering: Blocked = tag==Blocked; Review = state==Ready
//    (agent-verified); Starred = starred. Counts match, over the real mock.
// ---------------------------------------------------------------------------
// The status vocabulary BOTH surfaces read. It is one function precisely so a
// tab and its sidebar row cannot disagree about the same thread, and the three
// meanings the wire grew are the ones this pins down.
static void test_status_glyph_is_one_vocabulary() {
    std::printf("test_status_glyph_is_one_vocabulary\n");
    using namespace ecs::model;
    using api::ThreadState;
    using api::ThreadTag;
    using SG = StatusGlyph;

    // The four that were already shipped are UNCHANGED -- this wave adds
    // meanings, it does not reopen the four-glyph reduction.
    CHECK(status_glyph(mk_sum(ThreadState::Attention, ThreadTag::Blocked)) ==
          SG::Blocked);
    CHECK(status_glyph(mk_sum(ThreadState::Attention, ThreadTag::Failed)) ==
          SG::Blocked);
    CHECK(status_glyph(mk_sum(ThreadState::Running, ThreadTag::None)) ==
          SG::Running);
    CHECK(status_glyph(mk_sum(ThreadState::Working, ThreadTag::None)) ==
          SG::Running);
    CHECK(status_glyph(mk_sum(ThreadState::Ready, ThreadTag::Review)) ==
          SG::Done);
    CHECK(status_glyph(mk_sum(ThreadState::Unknown, ThreadTag::None)) ==
          SG::Idle);

    // Waiting is its own mark now, and it must not be caught by the Attention
    // catch-all that used to swallow it.
    CHECK(status_glyph(mk_sum(ThreadState::Attention, ThreadTag::Waiting)) ==
          SG::Waiting);

    // A freeze outranks everything, including a live run: nothing the reader
    // does clears it, so it is the most useful thing the row can say.
    api::SessionSummary frozen = mk_sum(ThreadState::Running, ThreadTag::None);
    frozen.frozen = true;
    CHECK(status_glyph(frozen) == SG::Frozen);
    api::SessionSummary frozenBlocked =
        mk_sum(ThreadState::Attention, ThreadTag::Blocked);
    frozenBlocked.frozen = true;
    CHECK(status_glyph(frozenBlocked) == SG::Frozen);

    // A pause is the quietest thing on the row: it says something only when
    // there is nothing louder to say.
    api::SessionSummary paused = mk_sum(ThreadState::Unknown, ThreadTag::None);
    paused.replies_paused = true;
    CHECK(status_glyph(paused) == SG::Paused);
    api::SessionSummary pausedBlocked =
        mk_sum(ThreadState::Attention, ThreadTag::Blocked);
    pausedBlocked.replies_paused = true;
    CHECK(status_glyph(pausedBlocked) == SG::Blocked);

    // A tab draws every status EXCEPT the settled one: an empty gutter already
    // says "nothing to report", and a dot on every tab hides the three that
    // mean something.
    CHECK(!status_shows_on_tab(SG::Idle));
    CHECK(status_shows_on_tab(SG::Frozen));
    CHECK(status_shows_on_tab(SG::Paused));
    CHECK(status_shows_on_tab(SG::Waiting));
    CHECK(status_shows_on_tab(SG::Blocked));
    CHECK(status_shows_on_tab(SG::Running));
    CHECK(status_shows_on_tab(SG::Done));

    // Asking outranks the live run around it, because the question is the
    // one thing on the row the reader can settle right now.
    api::SessionSummary asking = mk_sum(ThreadState::Running, ThreadTag::None);
    asking.asking = true;
    CHECK(status_glyph(asking) == SG::Asking);
    CHECK(status_label(SG::Asking) == "Waiting for your answer");
    CHECK(needs_you(asking));
    asking.frozen = true;
    CHECK(status_glyph(asking) == SG::Frozen);

    // Blocked and Waiting differ in shape and in what they say.
    CHECK(status_label(SG::Blocked) == "Blocked");
    CHECK(status_label(SG::Waiting) == "Waiting on you");
}

// The composer's brake. Frozen refuses input; halted only warns.
static void test_brake_refuses_only_what_it_must() {
    std::printf("test_brake_refuses_only_what_it_must\n");
    using namespace ecs::model;

    CHECK(!brake_for("s1", nullptr, nullptr).engaged);

    api::SessionSummary sum;
    sum.id = "s1";
    api::Session open;
    CHECK(!brake_for("s1", &sum, &open).engaged);

    // A freeze this thread owns names no session; one it inherited does.
    sum.frozen = true;
    sum.frozen_by = "s1";
    sum.frozen_reason = "canary owner is reviewing";
    Brake own = brake_for("s1", &sum, &open);
    CHECK(own.engaged);
    CHECK(own.refuses_input);
    CHECK(own.caption == "Frozen \xe2\x80\x94 canary owner is reviewing");

    // An inherited brake says so WITHOUT naming the session: `by` is an id,
    // and an id is not a name.
    sum.frozen_by = "root7";
    CHECK(brake_for("s1", &sum, &open).caption ==
          "Frozen by an ancestor thread \xe2\x80\x94 canary owner is reviewing");

    // A halt takes input -- it queues against a resume -- so it warns only.
    sum.frozen = false;
    sum.frozen_by.clear();
    sum.frozen_reason.clear();
    open.halted = true;
    Brake halt = brake_for("s1", &sum, &open);
    CHECK(halt.engaged);
    CHECK(!halt.refuses_input);
    CHECK(halt.caption ==
          "Halted \xe2\x80\x94 no run will start until it is resumed");
    open.halted_by = "root9";
    open.halted_reason = "the parent halted the whole subtree";
    CHECK(brake_for("s1", &sum, &open).caption ==
          "Halted by an ancestor thread \xe2\x80\x94 the parent halted the "
          "whole subtree");

    // Both at once says the stronger one, because it is the one that changes
    // what the composer will accept.
    sum.frozen = true;
    CHECK(brake_for("s1", &sum, &open).refuses_input);
    CHECK(brake_for("s1", &sum, &open).caption == "Frozen");
}

// A thread archived from the web or another Mac reads as archived here -- and
// this Mac can still say otherwise, or Unarchive would mean nothing.
static void test_server_archive_stamp_is_adopted() {
    std::printf("test_server_archive_stamp_is_adopted\n");
    using namespace ecs::model;

    api::SessionSummary s;
    CHECK(!is_archived(s));
    s.server_archived_at_ms = 1781520000000LL;
    CHECK(is_archived(s));
    CHECK(in_archived_view(s));
    // The local answer still wins both ways.
    s.archive_override = false;
    CHECK(!is_archived(s));
    s.archive_override.reset();
    s.server_archived_at_ms = 0;
    s.archive_override = true;
    CHECK(is_archived(s));
}

static void test_smart_view_filters() {
    std::printf("test_smart_view_filters\n");
    using namespace ecs::model;
    api::MockClient mm;
    auto r = mm.list_sessions();
    CHECK(r.ok);

    int blocked = 0, review = 0, starred = 0;
    for (const auto& s : r.value) {
        if (in_blocked_view(s)) ++blocked;
        if (in_review_view(s)) ++review;
        if (in_starred_view(s)) ++starred;
    }
    // The ported fixture has: 6 in the Blocked shelf — three blocked
    // (t1,t2,r1) and three failed (r7,r2,r9), which is the same six rows as
    // before the failure state existed and the same six the reference's own
    // Blocked badge counts. 3 review/ready (t4,r4,t5), and no starred row at
    // all — the fixture it mirrors has no pinned field, so the Starred view is
    // empty until the user stars one.
    CHECK(blocked == 6);
    CHECK(review == 3);
    CHECK(starred == 0);

    // The Blocked shelf is exactly the two stopped-and-wants-a-person tags. A
    // failed run rides with blocked (the reference app's shelf carves the same way) but
    // an Attention state alone does not put a row here.
    for (const auto& s : r.value)
        if (in_blocked_view(s))
            CHECK(s.tag == api::ThreadTag::Blocked ||
                  s.tag == api::ThreadTag::Failed);
    // Review view is exactly agent-verified (Ready) rows.
    for (const auto& s : r.value)
        if (in_review_view(s)) CHECK(s.state == api::ThreadState::Ready);
}

// ---------------------------------------------------------------------------
// 4) Tab model: opening a thread adds a tab; opening an already-open thread
//    FOCUSES it (no duplicate); closing the active tab falls back correctly.
// ---------------------------------------------------------------------------
static ecs::AppComponent& setup_app_with_sessions() {
    reset_world();
    auto& appE = afterhours::EntityHelper::createEntity();
    auto& app = appE.addComponent<ecs::AppComponent>();
    api::MockClient m;
    app.replace_sessions(m.list_sessions().value);  // so find_summary works for labels
    auto& stripE = afterhours::EntityHelper::createEntity();
    stripE.addComponent<ecs::TabStripComponent>();
    return app;
}

static ecs::TabStripComponent& the_strip() {
    // Mirror the app's find_singleton<> (EntityQuery-based), NOT the singleton
    // registry — the app registers these components via plain entities, not
    // registerSingleton, so get_singleton_cmp would return null here.
    auto q = afterhours::EntityQuery({.force_merge = true})
                 .whereHasComponent<ecs::TabStripComponent>()
                 .gen();
    return q[0].get().get<ecs::TabStripComponent>();
}

static void test_tab_open_focus_no_duplicate() {
    std::printf("test_tab_open_focus_no_duplicate\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    ecs::model::open_session_in_tab(strip, app, "t1");
    CHECK(strip.tabOrder.size() == 1);
    CHECK(app.pane().selectedId == "t1");
    CHECK(app.view == ecs::SmartView::Chat);
    CHECK(app.pane().requestOpenId == "t1");
    // Label comes from the summary title.
    {
        auto* e = ecs::model::active_tab_entity();
        CHECK(e != nullptr);
        CHECK(e->get<ecs::Tab>().label ==
              "stickers broke \xe2\x80\x94 concluded, D123456789 on you");
    }

    ecs::model::open_session_in_tab(strip, app, "t4");
    CHECK(strip.tabOrder.size() == 2);
    CHECK(app.pane().selectedId == "t4");

    // Re-opening t1 must FOCUS the existing tab, not create a duplicate.
    ecs::model::open_session_in_tab(strip, app, "t1");
    CHECK(strip.tabOrder.size() == 2);  // still two tabs
    CHECK(app.pane().selectedId == "t1");
    // Exactly one tab is active.
    int active = 0;
    for (auto id : strip.tabOrder) {
        auto o = afterhours::EntityHelper::getEntityForID(id);
        if (o.valid() && o->has<ecs::ActiveTab>()) ++active;
    }
    CHECK(active == 1);
}

static void test_tab_preview_keeps_one_slot() {
    std::printf("test_tab_preview_keeps_one_slot\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    auto tab_at = [&](size_t i) -> ecs::Tab& {
        // Force the pending-entity merge the app gets for free every frame:
        // a tab created by the call just above is not in the entity map until
        // some query merges it, and active_tab_entity's does.
        (void) ecs::model::active_tab_entity();
        auto o = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        return o.asE().get<ecs::Tab>();
    };

    // A sidebar row clicked once is a preview.
    ecs::model::open_session_in_tab(strip, app, "t1", /*keep=*/false);
    CHECK(strip.tabOrder.size() == 1);
    CHECK(!tab_at(0).keptOpen);
    CHECK(app.pane().selectedId == "t1");
    CHECK(ecs::model::tab_accessible_label(tab_at(0), true)
              .find("stickers broke") != std::string::npos);
    CHECK(ecs::model::tab_close_accessible_label(tab_at(0)).find(
              "stickers broke") != std::string::npos);

    // Clicking down a list does not leave a trail: the second glance REUSES the
    // preview tab — same slot, same entity, new thread.
    const auto firstId = strip.tabOrder[0];
    ecs::model::open_session_in_tab(strip, app, "t4", /*keep=*/false);
    CHECK(strip.tabOrder.size() == 1);
    CHECK(strip.tabOrder[0] == firstId);
    CHECK(tab_at(0).sessionId == "t4");
    CHECK(!tab_at(0).keptOpen);
    CHECK(tab_at(0).label == "finished, and wants you to read it");
    CHECK(tab_at(0).accessibleLabel.empty());
    CHECK(tab_at(0).closeAccessibleLabel.empty());
    CHECK(ecs::model::tab_accessible_label(tab_at(0), true) ==
          "Tab: finished, and wants you to read it, active");
    CHECK(ecs::model::tab_close_accessible_label(tab_at(0)) ==
          "Close tab: finished, and wants you to read it");

    // Asking for the thread you are already looking at is the second look, and
    // the second look keeps it.
    ecs::model::open_session_in_tab(strip, app, "t4", /*keep=*/false);
    CHECK(strip.tabOrder.size() == 1);
    CHECK(tab_at(0).keptOpen);

    // Now a kept tab is in the way, so the next preview gets its own slot
    // beside it rather than replacing it.
    ecs::model::open_session_in_tab(strip, app, "t1", /*keep=*/false);
    CHECK(strip.tabOrder.size() == 2);
    CHECK(tab_at(0).sessionId == "t4" && tab_at(0).keptOpen);
    CHECK(tab_at(1).sessionId == "t1" && !tab_at(1).keptOpen);
    CHECK(ecs::model::preview_tab_entity(strip) != nullptr);
    CHECK(ecs::model::preview_tab_entity(strip)->id == strip.tabOrder[1]);

    // And that one is replaced in turn, so there is never more than one.
    ecs::model::open_session_in_tab(strip, app, "t6", /*keep=*/false);
    CHECK(strip.tabOrder.size() == 2);
    CHECK(tab_at(1).sessionId == "t6");

    // An explicit open (restore, kickoff, "open in split") is a commitment, so
    // it defaults to kept and never eats the preview.
    ecs::model::open_session_in_tab(strip, app, "t13");
    CHECK(strip.tabOrder.size() == 3);
    CHECK(tab_at(2).keptOpen);
    CHECK(tab_at(1).sessionId == "t6" && !tab_at(1).keptOpen);

    // Keeping is idempotent, so every path that means it can just say it.
    auto& prev = *ecs::model::preview_tab_entity(strip);
    ecs::model::keep_tab(prev);
    ecs::model::keep_tab(prev);
    CHECK(prev.get<ecs::Tab>().keptOpen);
    CHECK(ecs::model::preview_tab_entity(strip) == nullptr);
}

// KICKOFF from the Home landing composer: the loader creates a brand-new
// open_session_in_tab. That MUST still create a tab + switch the view to Chat
// even though no summary exists yet (the list refresh lands a frame later).
// This is the regression guard for "no chat input" -> Home landing composer.
static void test_kickoff_opens_new_tab_without_summary() {
    std::printf("test_kickoff_opens_new_tab_without_summary\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();
    app.view = ecs::SmartView::Home;

    const std::string freshId = "brand-new-kickoff-id";
    CHECK(app.find_summary(freshId) == nullptr);  // not in the list yet

    ecs::model::open_session_in_tab(strip, app, freshId);
    CHECK(strip.tabOrder.size() == 1);
    CHECK(app.pane().selectedId == freshId);
    CHECK(app.view == ecs::SmartView::Chat);  // Home -> Chat transition
    CHECK(app.pane().requestOpenId ==
          freshId);  // loader fetches the transcript
    // With no summary, the label falls back to the id (no crash / empty label).
    {
        auto* e = ecs::model::active_tab_entity();
        CHECK(e != nullptr);
        CHECK(e->get<ecs::Tab>().label == freshId);
    }
}

static void test_tab_close_fallback() {
    std::printf("test_tab_close_fallback\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    ecs::model::open_session_in_tab(strip, app, "t1");
    ecs::model::open_session_in_tab(strip, app, "t4");
    ecs::model::open_session_in_tab(strip, app, "t5");
    CHECK(strip.tabOrder.size() == 3);
    CHECK(app.pane().selectedId == "t5");  // last opened is active

    // Close the active (last) tab -> fall back to the neighbor
    // (min(idx,size-1)).
    CHECK(ecs::model::request_close(strip, app, "t5", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(strip.tabOrder.size() == 2);
    CHECK(app.pane().selectedId == "t4");  // fell back to previous tab

    // Close a non-active tab (t1 at index 0) while t4 active -> t4 stays.
    CHECK(ecs::model::request_close(strip, app, "t1", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(strip.tabOrder.size() == 1);
    CHECK(app.pane().selectedId == "t4");

    // Close the last remaining tab -> back to Home digest, no open transcript.
    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Absent);
    CHECK(strip.tabOrder.empty());
    CHECK(app.pane().selectedId.empty());
    CHECK(app.view == ecs::SmartView::Home);
    CHECK(!app.pane().openSession.has_value());
}

static void test_tab_close_reconciles_both_panes() {
    std::printf("test_tab_close_reconciles_both_panes\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    ecs::model::open_session_in_tab(strip, app, "t1");
    ecs::model::open_session_in_tab(strip, app, "t4");
    ecs::model::open_session_in_tab(strip, app, "t5");
    (void) ecs::model::active_tab_entity();
    app.splitOpen = true;
    app.focusedPane = 0;
    app.panes[0].selectedId = "t5";
    app.panes[1].selectedId = "t1";
    app.panes[1].requestOpenId = "t1";
    api::MockClient mock;
    app.panes[1].openSession = mock.get_session("t1").value;

    auto closed = afterhours::EntityHelper::getEntityForID(strip.tabOrder[0]);
    CHECK(closed.valid());
    CHECK(ecs::model::request_close(strip, app, "t1", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(strip.tabOrder.size() == 2);
    CHECK(app.panes[0].selectedId == "t5");
    CHECK(app.panes[1].selectedId == "t4");
    CHECK(app.panes[1].requestOpenId == "t4");
    CHECK(!app.panes[1].openSession.has_value());
    CHECK(closed->cleanup);

    auto* active = ecs::model::active_tab_entity();
    CHECK(active != nullptr);
    CHECK(ecs::model::request_close(strip, app, active->get<ecs::Tab>().sessionId,
                                    ecs::model::CloseIntent::Aimed) == ecs::model::CloseOutcome::Closed);
    CHECK(strip.tabOrder.size() == 1);
    CHECK(app.panes[0].selectedId == "t4");
    CHECK(app.panes[1].selectedId == "t4");

    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(strip.tabOrder.empty());
    CHECK(app.panes[0].selectedId.empty());
    CHECK(app.panes[1].selectedId.empty());
    CHECK(!app.splitOpen);
    CHECK(app.view == ecs::SmartView::Home);
}

static void test_tab_switch_and_close_fallback_supersede_inflight_loads() {
    std::printf(
        "test_tab_switch_and_close_fallback_supersede_inflight_loads\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();
    api::MockClient mock;

    ecs::model::open_session_in_tab(strip, app, "t1");
    ecs::model::open_session_in_tab(strip, app, "t4");
    (void) ecs::model::active_tab_entity();
    auto t1 = afterhours::EntityHelper::getEntityForID(strip.tabOrder[0]);
    auto t4 = afterhours::EntityHelper::getEntityForID(strip.tabOrder[1]);
    CHECK(t1.valid());
    CHECK(t4.valid());

    ecs::model::switch_to_tab(app, t1.asE());
    auto& pane = app.pane();
    std::promise<api::Result<api::Session>> t1Network;
    std::promise<std::optional<api::Session>> t1Disk;
    std::promise<api::Result<api::Session>> t1Older;
    pane.transcriptPending = true;
    pane.transcriptPendingId = "t1";
    pane.transcriptFuture = t1Network.get_future();
    pane.diskReadPending = true;
    pane.diskReadId = "t1";
    pane.diskReadFuture = t1Disk.get_future();
    pane.loadingOlder = true;
    pane.loadOlderPendingId = "t1";
    pane.loadOlderFuture = t1Older.get_future();
    pane.anchorPending = "t1";
    pane.anchorPrevMsgCount = 17;

    ecs::model::switch_to_tab(app, t4.asE());
    CHECK(pane.selectedId == "t4");
    CHECK(pane.requestOpenId == "t4");
    CHECK(!pane.transcriptPending);
    CHECK(!pane.diskReadPending);
    CHECK(pane.supersededTranscriptFutures.size() == 1);
    CHECK(pane.supersededDiskReadFutures.size() == 1);
    CHECK(pane.supersededLoadOlderFutures.size() == 1);
    CHECK(pane.anchorPending.empty());
    CHECK(pane.anchorPrevMsgCount == 0);

    pane.openSession = mock.get_session("t4").value;
    t1Network.set_value(mock.get_session("t1"));
    t1Disk.set_value(mock.get_session("t1").value);
    t1Older.set_value(mock.get_session("t1"));
    pane.reap_superseded_loads();
    CHECK(pane.openSession->summary.id == "t4");

    std::promise<api::Result<api::Session>> t4Network;
    std::promise<std::optional<api::Session>> t4Disk;
    std::promise<api::Result<api::Session>> t4Older;
    pane.transcriptPending = true;
    pane.transcriptPendingId = "t4";
    pane.transcriptFuture = t4Network.get_future();
    pane.diskReadPending = true;
    pane.diskReadId = "t4";
    pane.diskReadFuture = t4Disk.get_future();
    pane.loadingOlder = true;
    pane.loadOlderPendingId = "t4";
    pane.loadOlderFuture = t4Older.get_future();

    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(pane.selectedId == "t1");
    CHECK(pane.requestOpenId == "t1");
    CHECK(!pane.transcriptPending);
    CHECK(!pane.diskReadPending);
    CHECK(pane.supersededTranscriptFutures.size() == 1);
    CHECK(pane.supersededDiskReadFutures.size() == 1);
    CHECK(pane.supersededLoadOlderFutures.size() == 1);

    pane.openSession = mock.get_session("t1").value;
    t4Network.set_value(mock.get_session("t4"));
    t4Disk.set_value(mock.get_session("t4").value);
    t4Older.set_value(mock.get_session("t4"));
    pane.reap_superseded_loads();
    CHECK(pane.openSession->summary.id == "t1");
}

static void test_split_retarget_supersedes_inflight_work() {
    std::printf("test_split_retarget_supersedes_inflight_work\n");
    auto& app = setup_app_with_sessions();
    auto& target = app.panes[1];
    api::MockClient mock;

    std::promise<api::Result<api::Session>> network;
    std::promise<std::optional<api::Session>> disk;
    std::promise<api::Result<api::Session>> older;
    target.selectedId = "t1";
    target.openSession = mock.get_session("t1").value;
    target.transcriptPending = true;
    target.transcriptPendingId = "t1";
    target.transcriptFuture = network.get_future();
    target.diskReadPending = true;
    target.diskReadId = "t1";
    target.diskReadFuture = disk.get_future();
    target.loadingOlder = true;
    target.loadOlderPendingId = "t1";
    target.loadOlderFuture = older.get_future();

    ecs::model::retarget_split_pane(target, "t4");
    CHECK(target.selectedId == "t4");
    CHECK(target.requestOpenId == "t4");
    CHECK(target.scrollBottomPending == "t4");
    CHECK(!target.transcriptPending);
    CHECK(!target.diskReadPending);
    CHECK(!target.loadingOlder);
    CHECK(target.supersededTranscriptFutures.size() == 1);
    CHECK(target.supersededDiskReadFutures.size() == 1);
    CHECK(target.supersededLoadOlderFutures.size() == 1);

    target.openSession = mock.get_session("t4").value;
    network.set_value(mock.get_session("t1"));
    disk.set_value(mock.get_session("t1").value);
    older.set_value(mock.get_session("t1"));
    target.reap_superseded_loads();
    CHECK(target.openSession->summary.id == "t4");
    CHECK(target.requestOpenId == "t4");
}

static void test_load_older_completion_stays_with_origin_pane() {
    std::printf("test_load_older_completion_stays_with_origin_pane\n");
    auto& app = setup_app_with_sessions();
    api::MockClient mock;
    app.splitOpen = true;
    app.panes[0].selectedId = "t1";
    app.panes[0].openSession = mock.get_session("t1").value;
    app.panes[1].selectedId = "t4";
    app.panes[1].openSession = mock.get_session("t4").value;

    std::promise<api::Result<api::Session>> leftPromise;
    std::promise<api::Result<api::Session>> rightPromise;
    app.panes[0].loadingOlder = true;
    app.panes[0].loadOlderPendingId = "t1";
    app.panes[0].loadOlderFuture = leftPromise.get_future();
    app.panes[1].loadingOlder = true;
    app.panes[1].loadOlderPendingId = "t4";
    app.panes[1].loadOlderFuture = rightPromise.get_future();

    app.focusedPane = 1;
    leftPromise.set_value(mock.get_session("t1"));
    rightPromise.set_value(mock.get_session("t4"));
    auto left = ecs::model::take_load_older_completion(app.panes[0]);
    auto right = ecs::model::take_load_older_completion(app.panes[1]);
    CHECK(left.has_value());
    CHECK(right.has_value());
    CHECK(ecs::model::apply_load_older_completion(app.panes[0], *left));
    CHECK(ecs::model::apply_load_older_completion(app.panes[1], *right));
    CHECK(app.focusedPane == 1);
    CHECK(app.panes[0].openSession->summary.id == "t1");
    CHECK(app.panes[1].openSession->summary.id == "t4");

    std::promise<api::Result<api::Session>> stalePromise;
    app.panes[0].loadingOlder = true;
    app.panes[0].loadOlderPendingId = "t1";
    app.panes[0].loadOlderFuture = stalePromise.get_future();
    app.panes[0].selectedId = "t4";
    app.panes[0].openSession = mock.get_session("t4").value;
    stalePromise.set_value(mock.get_session("t1"));
    auto stale = ecs::model::take_load_older_completion(app.panes[0]);
    CHECK(stale.has_value());
    CHECK(!ecs::model::apply_load_older_completion(app.panes[0], *stale));
    CHECK(app.panes[0].openSession->summary.id == "t4");
}

// (c) set requestOpenId so the loader reloads the transcript, and (d) set the
// Chat view — across repeated back-and-forth switches with no leak/duplicate.
static void test_tab_switch_between_open_tabs() {
    std::printf("test_tab_switch_between_open_tabs\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();
    ecs::model::open_session_in_tab(strip, app, "t1");
    ecs::model::open_session_in_tab(strip, app, "t4");
    ecs::model::open_session_in_tab(strip, app, "t5");
    CHECK(strip.tabOrder.size() == 3);

    auto tab_for = [&](const std::string& sid) -> afterhours::Entity* {
        for (auto id : strip.tabOrder) {
            auto o = afterhours::EntityHelper::getEntityForID(id);
            if (o.valid() && o->has<ecs::Tab>() &&
                o->get<ecs::Tab>().sessionId == sid)
                return &o.asE();
        }
        return nullptr;
    };
    auto active_count = [&]() {
        int n = 0;
        for (auto id : strip.tabOrder) {
            auto o = afterhours::EntityHelper::getEntityForID(id);
            if (o.valid() && o->has<ecs::ActiveTab>()) ++n;
        }
        return n;
    };

    // Switch to each open tab in turn (including back-and-forth) and assert the
    // invariants hold every time.
    for (const char* target : {"t1", "t5", "t4", "t1", "t4"}) {
        auto* e = tab_for(target);
        CHECK(e != nullptr);
        if (!e) continue;
        app.pane().requestOpenId.clear();  // prove the switch sets it fresh
        ecs::model::switch_to_tab(app, *e);
        CHECK(app.pane().selectedId == target);
        CHECK(app.pane().requestOpenId ==
              target);  // triggers transcript reload
        CHECK(app.view == ecs::SmartView::Chat);
        CHECK(active_count() == 1);         // exactly one active, no leak/dup
        CHECK(strip.tabOrder.size() == 3);  // switching never adds/removes tabs
    }
}

// ---------------------------------------------------------------------------
// 4d) Tab REORDER (drag-to-rearrange): the drop-index geometry and the
//     erase+insert reorder are PURE (model::compute_drop_index /
//     model::reorder_tab), so we exercise the "drag tab i, drop at j" contract
//     deterministically without a live mouse. The render/input header only
//     computes a draggedCenterX and hands it to these same functions, so the
//     tested logic is the shipped logic.
// ---------------------------------------------------------------------------
static void test_tab_reorder_drop_index() {
    std::printf("test_tab_reorder_drop_index\n");
    // 4 slots, first slot left edge at x=100, each slot 100px wide (stride).
    const float stripX = 100.0f;
    const float stride = 100.0f;
    const size_t n = 4;  // slot centers: 150, 250, 350, 450

    // A center sitting squarely over each slot maps to that slot's index.
    CHECK(ecs::model::compute_drop_index(150.0f, stripX, stride, n) == 0);
    CHECK(ecs::model::compute_drop_index(250.0f, stripX, stride, n) == 1);
    CHECK(ecs::model::compute_drop_index(350.0f, stripX, stride, n) == 2);
    CHECK(ecs::model::compute_drop_index(450.0f, stripX, stride, n) == 3);

    // Past the ends clamps to first / last.
    CHECK(ecs::model::compute_drop_index(-999.0f, stripX, stride, n) == 0);
    CHECK(ecs::model::compute_drop_index(9999.0f, stripX, stride, n) == 3);

    // Dragging left over slot 0's band -> 0; over slot 1's band -> 1.
    CHECK(ecs::model::compute_drop_index(120.0f, stripX, stride, n) == 0);
    CHECK(ecs::model::compute_drop_index(230.0f, stripX, stride, n) == 1);

    // Single tab (or zero stride) -> no meaningful drop; index 0.
    CHECK(ecs::model::compute_drop_index(500.0f, stripX, stride, 1) == 0);
    CHECK(ecs::model::compute_drop_index(500.0f, stripX, 0.0f, n) == 0);
}

// Assert the shipped erase+insert reorder against explicit before/after orders,
// AND that reordering never disturbs which tab is active (order-only).
static void test_tab_reorder_moves_and_preserves_active() {
    std::printf("test_tab_reorder_moves_and_preserves_active\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    ecs::model::open_session_in_tab(strip, app, "t1");  // idx 0
    ecs::model::open_session_in_tab(strip, app, "t4");  // idx 1
    ecs::model::open_session_in_tab(strip, app, "t5");  // idx 2 (active)
    CHECK(strip.tabOrder.size() == 3);

    // Record the active tab entity + its session before any reorder.
    auto* activeBefore = ecs::model::active_tab_entity();
    CHECK(activeBefore != nullptr);
    auto activeId = activeBefore->id;
    std::string activeSid = activeBefore->get<ecs::Tab>().sessionId;  // "t5"
    std::string selectedBefore = app.pane().selectedId;

    auto sid_at = [&](size_t i) {
        auto o = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        return o->get<ecs::Tab>().sessionId;
    };

    // Drag the first tab (t1, idx 0) and drop it at the end (idx 2).
    ecs::model::reorder_tab(strip, 0, 2);
    CHECK(strip.tabOrder.size() == 3);  // no add/remove
    CHECK(sid_at(0) == "t4");
    CHECK(sid_at(1) == "t5");
    CHECK(sid_at(2) == "t1");

    // Drag the last tab (t1, idx 2) back to the front (idx 0).
    ecs::model::reorder_tab(strip, 2, 0);
    CHECK(sid_at(0) == "t1");
    CHECK(sid_at(1) == "t4");
    CHECK(sid_at(2) == "t5");

    // Middle move: idx 1 -> idx 0.
    ecs::model::reorder_tab(strip, 1, 0);
    CHECK(sid_at(0) == "t4");
    CHECK(sid_at(1) == "t1");
    CHECK(sid_at(2) == "t5");

    // The ACTIVE tab and app selection are untouched by reordering.
    auto* activeAfter = ecs::model::active_tab_entity();
    CHECK(activeAfter != nullptr);
    CHECK(activeAfter->id == activeId);
    CHECK(activeAfter->get<ecs::Tab>().sessionId == activeSid);  // still "t5"
    CHECK(app.pane().selectedId == selectedBefore);
    // Exactly one active tab still.
    int active = 0;
    for (auto id : strip.tabOrder) {
        auto o = afterhours::EntityHelper::getEntityForID(id);
        if (o.valid() && o->has<ecs::ActiveTab>()) ++active;
    }
    CHECK(active == 1);
}

// Edge cases: no-op reorders must not corrupt the order (single tab, equal
// from/to, out-of-range indices).
static void test_tab_reorder_edge_cases() {
    std::printf("test_tab_reorder_edge_cases\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    // Single tab -> dragging is a no-op.
    ecs::model::open_session_in_tab(strip, app, "t1");
    ecs::model::reorder_tab(strip, 0, 0);
    CHECK(strip.tabOrder.size() == 1);

    ecs::model::open_session_in_tab(strip, app, "t4");
    ecs::model::open_session_in_tab(strip, app, "t5");
    auto snapshot = strip.tabOrder;  // [t1, t4, t5]

    ecs::model::reorder_tab(strip, 1, 1);  // equal -> no-op
    CHECK(strip.tabOrder == snapshot);
    ecs::model::reorder_tab(strip, 99, 0);  // from OOR -> no-op
    CHECK(strip.tabOrder == snapshot);
    ecs::model::reorder_tab(strip, 0, 99);  // to OOR -> no-op
    CHECK(strip.tabOrder == snapshot);
}

// ---------------------------------------------------------------------------
// Chrome-style overflow width + horizontal scroll math (pure model). These are
// the SHIPPED functions the tab bar uses to size tabs and clamp the scroll
// offset, exercised directly (no window / no mouse).
// ---------------------------------------------------------------------------
static void test_tab_overflow_width() {
    std::printf("test_tab_overflow_width\n");
    const float minW = ecs::model::kTabMinWidth;
    const float maxW = ecs::model::kTabMaxWidth;
    const float gap = ecs::model::kTabGap;

    CHECK(maxW == 212.0f && minW == 98.0f && gap == 6.0f);

    // A single tab in a wide strip is capped at maxW (doesn't stretch huge).
    CHECK(ecs::model::compute_tab_width(1200.0f, 1, minW, maxW, gap) == maxW);
    // Two tabs still capped (2*212 + gap < 1200).
    CHECK(ecs::model::compute_tab_width(1200.0f, 2, minW, maxW, gap) == maxW);

    // Enough tabs that the uniform share drops below maxW but stays above minW:
    // 5 tabs in 1000px -> ~(1000 - 16)/5 = 196.8px, between min and max.
    float w5 = ecs::model::compute_tab_width(1000.0f, 5, minW, maxW, gap);
    CHECK(w5 > minW && w5 < maxW);
    CHECK(std::fabs(w5 - (1000.0f - gap * 4.0f) / 5.0f) < 0.01f);

    // Many tabs: the share would go below minW, so it CLAMPS at minW (Chrome
    // stops shrinking and scrolls instead). 40 tabs in 300px -> way under min.
    CHECK(ecs::model::compute_tab_width(300.0f, 40, minW, maxW, gap) == minW);

    // Zero tabs -> maxW (well-defined, unused).
    CHECK(ecs::model::compute_tab_width(500.0f, 0, minW, maxW, gap) == maxW);

    // Padding fits the tab the strip actually drew. A whole mini tab keeps
    // 4 and 20 exactly; the 2pt sliver at a cell's edge used to ask for all
    // 24 and warn once per cell per fold.
    const auto whole = ecs::model::tab_padding(132.0f, 4.0f, 20.0f);
    CHECK(whole.left == 4.0f && whole.right == 20.0f);
    const auto sliver = ecs::model::tab_padding(2.0f, 4.0f, 20.0f);
    CHECK(sliver.left + sliver.right <= 2.0f);
    const auto clipped = ecs::model::tab_padding(18.0f, 4.0f, 20.0f);
    CHECK(clipped.left == 4.0f && clipped.right == 14.0f);
    CHECK(ecs::model::tab_padding(-3.0f, 4.0f, 20.0f).left == 0.0f);
}

static void test_tab_visible_span() {
    std::printf("test_tab_visible_span\n");
    // The 1100pt window's own run, so the cases read as the strip a
    // reader has: tabs from 305 to the + column at 1051, 98pt each.
    const float left = 305.0f, right = 1051.0f, w = 98.0f;
    const auto whole = ecs::model::visible_tab_span(409.0f, w, left, right);
    CHECK(whole.visible && !whole.clipped());
    CHECK(whole.x == 409.0f && whole.width == w);
    // Flush with either edge is still whole.
    CHECK(!ecs::model::visible_tab_span(left, w, left, right).clipped());
    CHECK(!ecs::model::visible_tab_span(right - w, w, left, right).clipped());
    // Straddling the left: the span starts at the run, not under the
    // sidebar, and keeps only the part past it. This is the case the
    // strip used to flag without moving, title and all.
    const auto partialLeft = ecs::model::visible_tab_span(253.0f, w, left, right);
    CHECK(partialLeft.visible && partialLeft.clippedLeft && !partialLeft.clippedRight);
    CHECK(partialLeft.x == left && partialLeft.width == 46.0f);
    const auto partialRight = ecs::model::visible_tab_span(1033.0f, w, left, right);
    CHECK(partialRight.visible && partialRight.clippedRight && !partialRight.clippedLeft);
    CHECK(partialRight.x == 1033.0f && partialRight.width == 18.0f);
    // A run narrower than one tab cuts both sides of it.
    const auto both = ecs::model::visible_tab_span(300.0f, w, 320.0f, 360.0f);
    CHECK(both.visible && both.clippedLeft && both.clippedRight);
    CHECK(both.x == 320.0f && both.width == 40.0f);
    // Off either end, and touching an edge from outside, shows nothing.
    CHECK(!ecs::model::visible_tab_span(100.0f, w, left, right).visible);
    CHECK(!ecs::model::visible_tab_span(1200.0f, w, left, right).visible);
    CHECK(!ecs::model::visible_tab_span(left - w, w, left, right).visible);
    CHECK(!ecs::model::visible_tab_span(right, w, left, right).visible);
    // Degenerate input doesn't invent a sliver to draw or press.
    CHECK(!ecs::model::visible_tab_span(400.0f, 0.0f, left, right).visible);
    CHECK(!ecs::model::visible_tab_span(400.0f, -10.0f, left, right).visible);
    CHECK(!ecs::model::visible_tab_span(400.0f, w, right, left).visible);
    CHECK(!ecs::model::visible_tab_span(400.0f, w, left, left).visible);
}

static void test_tab_scroll_clamp_and_max() {
    std::printf("test_tab_scroll_clamp_and_max\n");
    const float gap = 3.0f;
    const float tabW = 40.0f;

    // Content that fits -> no scroll possible (maxScroll == 0), any offset
    // clamps to 0.
    float fitMax = ecs::model::compute_max_scroll(1000.0f, 3, tabW, gap);
    CHECK(fitMax == 0.0f);
    CHECK(ecs::model::clamp_scroll(50.0f, fitMax) == 0.0f);
    CHECK(ecs::model::clamp_scroll(-50.0f, fitMax) == 0.0f);

    // Content overflows: 20 tabs @ 40px + 19 gaps = 800 + 57 = 857; strip 300
    // -> maxScroll 557.
    float ovMax = ecs::model::compute_max_scroll(300.0f, 20, tabW, gap);
    CHECK(std::fabs(ovMax - (857.0f - 300.0f)) < 0.01f);
    // Clamp respects [0, maxScroll].
    CHECK(ecs::model::clamp_scroll(-10.0f, ovMax) == 0.0f);
    CHECK(ecs::model::clamp_scroll(9999.0f, ovMax) == ovMax);
    CHECK(ecs::model::clamp_scroll(100.0f, ovMax) == 100.0f);
}

static void test_tab_scroll_to_show_active() {
    std::printf("test_tab_scroll_to_show_active\n");
    const float gap = 3.0f;
    const float tabW = 40.0f;
    const float stripW = 200.0f;  // fits ~4-5 tabs
    const size_t n = 20;          // overflows
    const float stride = tabW + gap;

    // Tab already fully visible at offset 0 (index 0) -> offset unchanged (0).
    CHECK(ecs::model::scroll_to_show(0, 0.0f, stripW, tabW, gap, n) == 0.0f);

    // A far-right tab (index 19): its left edge = 19*43 = 817, right = 857.
    // From offset 0 it's off-screen-right, so scroll so its right aligns to the
    // strip's right: 857 - 200 = 657, clamped to maxScroll.
    float maxScroll = ecs::model::compute_max_scroll(stripW, n, tabW, gap);
    float toRight = ecs::model::scroll_to_show(19, 0.0f, stripW, tabW, gap, n);
    CHECK(std::fabs(toRight - (817.0f + tabW - stripW)) < 0.01f);
    CHECK(toRight <= maxScroll + 0.01f);

    // A tab to the LEFT of the current viewport scrolls left to reveal its left
    // edge. Start scrolled far right, then show index 0 -> offset becomes its
    // left edge (0).
    CHECK(ecs::model::scroll_to_show(0, maxScroll, stripW, tabW, gap, n) ==
          0.0f);

    // A tab already inside the viewport keeps the current offset. At offset
    // 100, index 3 sits at [129,169] within [100,300] -> unchanged.
    (void) stride;
    CHECK(ecs::model::scroll_to_show(3, 100.0f, stripW, tabW, gap, n) ==
          100.0f);
}

static void test_tab_wheel_semantics() {
    std::printf("test_tab_wheel_semantics\n");
    CHECK(ecs::model::horizontal_scroll_delta(2.0f, 7.0f, true, false) == 2.0f);
    CHECK(ecs::model::horizontal_scroll_delta(0.0f, 3.0f, true, false) == 3.0f);
    CHECK(ecs::model::horizontal_scroll_delta(0.0f, -4.0f, false, true) ==
          -4.0f);
    CHECK(ecs::model::horizontal_scroll_delta(5.0f, 2.0f, false, false) ==
          0.0f);
    CHECK(ecs::model::horizontal_scroll_delta(0.0f, 2.0f, false, false) ==
          0.0f);

    const float maxScroll = 557.0f;
    const float stride = 43.0f;
    CHECK(ecs::model::clamp_scroll(100.0f - 2.0f * stride, maxScroll) == 14.0f);
    CHECK(ecs::model::clamp_scroll(100.0f - (-2.0f) * stride, maxScroll) ==
          186.0f);
}

static void test_tab_drag_across_scrolled_overflow() {
    std::printf("test_tab_drag_across_scrolled_overflow\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();
    for (const char* id : {"t1", "t2", "t3", "t4", "t5", "t6"})
        ecs::model::open_session_in_tab(strip, app, id);
    (void) ecs::model::active_tab_entity();

    const float baseX = 284.0f - 86.0f;
    const float stride = 44.0f;
    const size_t to = ecs::model::compute_drop_index(388.0f, baseX, stride,
                                                     strip.tabOrder.size());
    CHECK(to == 4);
    ecs::model::reorder_tab(strip, 1, to);
    auto sid_at = [&](size_t i) {
        auto o = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        return o->get<ecs::Tab>().sessionId;
    };
    CHECK(sid_at(0) == "t1");
    CHECK(sid_at(1) == "t3");
    CHECK(sid_at(2) == "t4");
    CHECK(sid_at(3) == "t5");
    CHECK(sid_at(4) == "t2");
    CHECK(sid_at(5) == "t6");
}

// Close others preserves pinned tabs and retargets panes whose tab closed.
static void test_tab_close_others() {
    std::printf("test_tab_close_others\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    ecs::model::open_session_in_tab(strip, app, "t1", true, true);
    ecs::model::open_session_in_tab(strip, app, "t4");
    ecs::model::open_session_in_tab(strip, app, "t5");
    ecs::model::open_session_in_tab(strip, app, "t6", true, true);
    (void) ecs::model::active_tab_entity();
    app.splitOpen = true;
    app.focusedPane = 0;
    app.panes[0].selectedId = "t6";
    app.panes[1].selectedId = "t5";
    app.panes[1].requestOpenId = "t5";

    // The reference's rule (TabStrip.swift closeAll(except:) over
    // TabModel.close): one close per eligible tab, kept-open tabs
    // spared, and the selection moves ONLY when the selected tab was among
    // the closed. Here t6 is pinned and active, so it stays active; only t5
    // goes. The pane that showed t5 falls back to t5's neighbour (t6), the
    // same rule a single x applies.
    ecs::model::close_others(strip, app, "t4");
    CHECK(strip.tabOrder.size() == 3);
    auto sid_at = [&](size_t i) {
        auto o = afterhours::EntityHelper::getEntityForID(strip.tabOrder[i]);
        return o->get<ecs::Tab>().sessionId;
    };
    CHECK(sid_at(0) == "t1");
    CHECK(sid_at(1) == "t4");
    CHECK(sid_at(2) == "t6");
    CHECK(afterhours::EntityHelper::getEntityForID(strip.tabOrder[0])
              ->get<ecs::Tab>()
              .pinned);
    CHECK(afterhours::EntityHelper::getEntityForID(strip.tabOrder[2])
              ->get<ecs::Tab>()
              .pinned);
    CHECK(app.panes[0].selectedId == "t6");
    // The split's other pane showed a closed tab: it falls back to the kept
    // tab (the one fallback a bulk close carries for panes that lost theirs).
    CHECK(app.panes[1].selectedId == "t4");
    CHECK(app.panes[1].requestOpenId == "t4");
    auto stillActive = afterhours::EntityHelper::getEntityForID(strip.tabOrder[2]);
    CHECK(stillActive.valid());
    CHECK(stillActive->get<ecs::Tab>().sessionId == "t6");
    CHECK(stillActive->has<ecs::ActiveTab>());

    // And when the ACTIVE tab is among the closed, the selection lands on
    // the first survivor at or after its slot (else the last survivor) --
    // the reference's neighbour walk over the batch. Order t1 t4 t6 t5 with
    // t5 active and closed: nothing survives after t5, so the last survivor
    // before it, t6 (pinned), takes the selection -- not the menu's t4.
    ecs::model::switch_to_tab(app, afterhours::EntityHelper::getEntityForID(strip.tabOrder[1]).asE());
    ecs::model::open_session_in_tab(strip, app, "t5");  // order: t1 t4 t6 t5, t5 active
    ecs::model::close_others(strip, app, "t4");         // closes t5 only
    CHECK(strip.tabOrder.size() == 3);
    CHECK(sid_at(2) == "t6");
    CHECK(app.panes[0].selectedId == "t6");
    CHECK(afterhours::EntityHelper::getEntityForID(strip.tabOrder[2])->has<ecs::ActiveTab>());

    int active = 0;
    for (auto id : strip.tabOrder) {
        auto o = afterhours::EntityHelper::getEntityForID(id);
        if (o.valid() && o->has<ecs::ActiveTab>()) ++active;
    }
    CHECK(active == 1);

    const auto snapshot = strip.tabOrder;
    ecs::model::close_others(strip, app, "t4");
    CHECK(strip.tabOrder == snapshot);
    ecs::model::close_others(strip, app, "does-not-exist");
    CHECK(strip.tabOrder == snapshot);
}

static void test_an_aimed_close_of_a_pinned_tab_is_refused_and_lights_the_pin() {
    std::printf("test_an_aimed_close_of_a_pinned_tab_is_refused_and_lights_the_pin\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();
    hanabi::ui_clock::headless_run() = true;
    hanabi::ui_clock::test_offset_seconds() = 100.0;
    hanabi::ui_clock::reduce_motion_override() = false;
    hanabi::tab_keep_flash::store().forget("t4");
    hanabi::tab_keep_flash::store().forget("t1");

    ecs::model::open_session_in_tab(strip, app, "t1");
    ecs::model::open_session_in_tab(strip, app, "t4", true, true);
    CHECK(strip.tabOrder.size() == 2);
    CHECK(app.pane().selectedId == "t4");
    CHECK(!hanabi::tab_keep_flash::store().is_lit("t4"));

    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Refused);
    CHECK(strip.tabOrder.size() == 2);
    CHECK(app.pane().selectedId == "t4");
    CHECK(hanabi::tab_keep_flash::store().is_lit("t4"));
    CHECK(!hanabi::tab_keep_flash::store().is_lit("t1"));
    CHECK(app.requestSetArchiveId.empty());

    hanabi::ui_clock::test_offset_seconds() = 100.2;
    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Refused);
    CHECK(hanabi::tab_keep_flash::store().is_lit("t4"));
    hanabi::ui_clock::test_offset_seconds() = 100.43;
    CHECK(hanabi::tab_keep_flash::store().mark("t4", hanabi::ui_clock::now_seconds(), false).lit);
    hanabi::ui_clock::test_offset_seconds() = 100.45;
    CHECK(!hanabi::tab_keep_flash::store().mark("t4", hanabi::ui_clock::now_seconds(), false).lit);

    CHECK(ecs::model::request_close(strip, app, "t1", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(strip.tabOrder.size() == 1);
    CHECK(app.pane().selectedId == "t4");

    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Forced) ==
          ecs::model::CloseOutcome::Closed);
    CHECK(strip.tabOrder.empty());
    CHECK(!hanabi::tab_keep_flash::store().is_lit("t4"));
    CHECK(app.view == ecs::SmartView::Home);

    hanabi::ui_clock::test_offset_seconds() = 200.0;
    ecs::model::open_session_in_tab(strip, app, "t1");
    ecs::model::open_session_in_tab(strip, app, "t4", true, true);
    ecs::model::open_session_in_tab(strip, app, "t5");
    CHECK(ecs::model::request_close(strip, app, "t4", ecs::model::CloseIntent::Aimed) ==
          ecs::model::CloseOutcome::Refused);
    CHECK(hanabi::tab_keep_flash::store().is_lit("t4"));
    for (auto tabId : strip.tabOrder) {
        auto o = afterhours::EntityHelper::getEntityForID(tabId);
        if (o.valid() && o->has<ecs::Tab>() && o->get<ecs::Tab>().sessionId == "t4")
            ecs::model::set_tab_pinned(o->get<ecs::Tab>(), false);
    }
    ecs::model::close_others(strip, app, "t5");
    CHECK(strip.tabOrder.size() == 1);
    CHECK(!hanabi::tab_keep_flash::store().is_lit("t4"));
    CHECK(!hanabi::tab_keep_flash::store().fading("t4"));
    ecs::model::open_session_in_tab(strip, app, "t4", true, true);
    CHECK(!hanabi::tab_keep_flash::store().mark("t4", hanabi::ui_clock::now_seconds(), false).lit);
    ecs::model::close_all(strip, app);
    CHECK(strip.tabOrder.empty());

    hanabi::ui_clock::reduce_motion_override().reset();
    hanabi::ui_clock::test_offset_seconds() = 0.0;
    hanabi::ui_clock::headless_run() = false;
}

static void test_pinning_keeps_and_restores_tabs() {
    std::printf("test_pinning_keeps_and_restores_tabs\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();

    ecs::model::open_session_in_tab(strip, app, "t1", false);
    auto* tab = ecs::model::active_tab_entity();
    CHECK(tab != nullptr);
    CHECK(!tab->get<ecs::Tab>().keptOpen);
    ecs::model::set_tab_pinned(tab->get<ecs::Tab>(), true);
    CHECK(tab->get<ecs::Tab>().pinned);
    CHECK(tab->get<ecs::Tab>().keptOpen);
    ecs::model::set_tab_pinned(tab->get<ecs::Tab>(), false);
    CHECK(!tab->get<ecs::Tab>().pinned);
    CHECK(tab->get<ecs::Tab>().keptOpen);

    ecs::model::open_session_in_tab(strip, app, "t4", true, true);
    tab = ecs::model::active_tab_entity();
    CHECK(tab != nullptr);
    CHECK(tab->get<ecs::Tab>().pinned);
    CHECK(tab->get<ecs::Tab>().keptOpen);

    auto& restored = tab->get<ecs::Tab>();
    const std::string& first = ecs::model::tab_accessible_label(restored, true);
    const char* firstData = first.data();
    const std::string& second =
        ecs::model::tab_accessible_label(restored, true);
    CHECK(second.data() == firstData);
    CHECK(second == "Tab: finished, and wants you to read it, pinned, active");
}

static void test_thread_links() {
    std::printf("test_thread_links\n");
    using ecs::model::deep_link_for;
    using ecs::model::has_web_base;
    using ecs::model::web_base_for;
    using ecs::model::web_url_for;
    CHECK(web_url_for("https://example.test", "t5") == "https://example.test/t5");
    CHECK(web_url_for("https://example.test/", "abc-123") == "https://example.test/abc-123");
    CHECK(web_url_for("https://example.test//", "t5") == "https://example.test/t5");
    CHECK(web_url_for("  https://example.test/session  ", "t5") ==
          "https://example.test/session/t5");
    CHECK(web_url_for("HTTP://Example.test", "t5") == "HTTP://Example.test/t5");
    CHECK(has_web_base("http://localhost:8080"));
    CHECK(web_url_for("", "t5").empty());
    CHECK(!has_web_base(""));
    CHECK(!has_web_base("   "));
    CHECK(!has_web_base("/"));
    CHECK(!has_web_base("https://"));
    CHECK(web_base_for(std::string(product_branding::kUrlScheme) + "://thread").empty());
    CHECK(web_base_for("ftp://example.test").empty());
    CHECK(web_base_for("example.test").empty());
    CHECK(web_url_for("example.test", "t5").empty());
    CHECK(deep_link_for("t5") == std::string(product_branding::kUrlScheme) + "://thread/t5");
    CHECK(deep_link_for("abc-123") ==
          std::string(product_branding::kUrlScheme) + "://thread/abc-123");
    CHECK(deep_link_for("t5") != web_url_for("https://example.test", "t5"));
}

// ---------------------------------------------------------------------------
// 5) http adapter defaults: with no env config, make_client() returns the

//    mock; a default summary (what the generic http adapter yields) is calm.
// ---------------------------------------------------------------------------
static void test_backend_agnostic_defaults() {
    std::printf("test_backend_agnostic_defaults\n");
    unsetenv("HANABI_BACKEND");
    unsetenv("HANABI_BASE_URL");
    unsetenv("HANABI_API_BASE_URL");
    unsetenv("HANABI_TOKEN");
    // Isolate from any real ~/.config/hanabi/config.json on this machine: point
    // HANABI_CONFIG at a path that cannot exist so from_env() genuinely sees
    // "no config file" and the zero-config mock default is what's under test
    // (otherwise a developer's real http config.json would shadow the default).
    setenv("HANABI_CONFIG", "/nonexistent/hanabi/config.json.test", 1);
    api::Config c = api::Config::from_env();
    CHECK(c.backend == "mock");
    CHECK(!c.http_ready());
    auto client = api::make_client(c);
    CHECK(client != nullptr);
    CHECK(client->backend_label() == "mock");

    // Requesting http with no base url still falls back to mock (no crash).
    api::Config h;
    h.backend = "http";
    h.base_url = "";
    auto hc = api::make_client(h);
    CHECK(hc != nullptr);
    CHECK(hc->backend_label() == "mock");

    // A default summary (the generic http adapter's degraded output) is calm:
    // Unknown state, no tag, not starred, no folder.
    api::SessionSummary def;
    CHECK(def.state == api::ThreadState::Unknown);
    CHECK(def.tag == api::ThreadTag::None);
    CHECK(!def.starred);
    CHECK(def.folder.empty());
    // And it draws the settled mark — every row has one, so "nothing to
    // report" is a mark too, never a blank slot.
    CHECK(ecs::model::status_glyph(def) == ecs::model::StatusGlyph::Idle);
}

// ---------------------------------------------------------------------------
// 6) Transcript LRU cache (Phase X). The cache (last 20 msgs x last 5 threads)
//    lives in the app layer behind api::Client so mock + http both benefit.
//    We assert the SHIPPED decision: on a cache HIT the transcript is served
//    synchronously and NO get_session fetch fires; on a MISS the fetch runs
//    and the result is inserted (capped to 20 msgs); the 6th distinct thread
//    evicts the LRU; re-opening an evicted thread re-fetches.
//
//    Fetch-counting is done with an instrumented Client wrapper. The loader's
//    real resolution logic is mirrored by resolve_transcript() below, which
//    calls the SAME TranscriptCache methods the LoaderSystem calls (cache.get
//    on open, cache.put on a miss's result) — so the tested logic IS the
//    shipped logic. (The loader wraps the miss fetch in std::async; here we run
//    it synchronously to keep the test deterministic and headless.)
// ---------------------------------------------------------------------------

// Instrumented client: counts get_session calls to prove cache hits avoid a
// fetch. Delegates to the mock for the actual (deterministic) data.
struct CountingClient : api::Client {
    api::MockClient inner;
    int getSessionCalls = 0;

    std::string backend_label() const override { return inner.backend_label(); }
    api::Result<std::vector<api::SessionSummary>> list_sessions() override {
        return inner.list_sessions();
    }
    api::Result<api::Session> get_session(const std::string& id) override {
        ++getSessionCalls;
        return inner.get_session(id);
    }
};

// Mirrors LoaderSystem's transcript resolution: cache HIT -> serve
// synchronously (no fetch); MISS -> fetch + insert (capped). Returns true on a
// cache hit (i.e. NO fetch happened).
static bool resolve_transcript(ecs::AppComponent& app, api::Client& client,
                               const std::string& id) {
    app.pane().selectedId = id;
    if (auto hit = app.transcriptCache.get(id)) {
        app.pane().openSession = std::move(*hit);
        app.pane().transcriptState = ecs::LoadState::Loaded;
        return true;  // synchronous hit, no fetch
    }
    auto r = client.get_session(id);
    if (r.ok) {
        app.transcriptCache.put(r.value);
        app.pane().openSession = std::move(r.value);
        app.pane().transcriptState = ecs::LoadState::Loaded;
    } else {
        app.pane().openSession.reset();
        app.pane().transcriptState = ecs::LoadState::Error;
    }
    return false;  // miss -> fetched
}

static void test_transcript_cache() {
    std::printf("test_transcript_cache\n");
    reset_world();
    auto& appE = afterhours::EntityHelper::createEntity();
    auto& app = appE.addComponent<ecs::AppComponent>();
    CountingClient client;

    // (a) First open of t1 is a MISS -> fetches once, serves + caches.
    bool hit = resolve_transcript(app, client, "t1");
    CHECK(!hit);
    CHECK(client.getSessionCalls == 1);
    CHECK(app.pane().openSession.has_value());
    CHECK(app.pane().transcriptState == ecs::LoadState::Loaded);
    CHECK(app.transcriptCache.contains("t1"));

    // (a) Re-opening t1 is a cache HIT -> served SYNCHRONOUSLY, NO new fetch.
    hit = resolve_transcript(app, client, "t1");
    CHECK(hit);
    CHECK(client.getSessionCalls == 1);  // unchanged: no fetch on a hit
    CHECK(app.pane().openSession.has_value());
    CHECK(app.pane().openSession->summary.id == "t1");

    // (b) Cached transcript is capped at 20 messages (most-recent).
    {
        auto cached = app.transcriptCache.get("t1");
        CHECK(cached.has_value());
        CHECK(cached->messages.size() <=
              ecs::model::kCacheMaxMessagesPerThread);
        // And the cap is over the LAST 20: verify the tail matches the source.
        auto full = client.inner.get_session("t1");
        CHECK(full.ok);
        if (full.value.messages.size() >
            ecs::model::kCacheMaxMessagesPerThread) {
            CHECK(cached->messages.size() ==
                  ecs::model::kCacheMaxMessagesPerThread);
            CHECK(cached->messages.back().id == full.value.messages.back().id);
        }
    }

    // Cap is genuinely enforced even for an oversized synthetic transcript.
    {
        api::Session big;
        big.summary.id = "big";
        for (int i = 0; i < 50; ++i) {
            api::Message m;
            m.id = "bm" + std::to_string(i);
            big.messages.push_back(m);
        }
        app.transcriptCache.put(big);
        auto got = app.transcriptCache.get("big");
        CHECK(got.has_value());
        CHECK(got->messages.size() == ecs::model::kCacheMaxMessagesPerThread);
        CHECK(got->messages.back().id == "bm49");   // kept the newest
        CHECK(got->messages.front().id == "bm30");  // dropped the oldest 30
    }

    // Fresh app for the eviction test so recency is well-defined.
    reset_world();
    auto& app2E = afterhours::EntityHelper::createEntity();
    auto& app2 = app2E.addComponent<ecs::AppComponent>();
    CountingClient client2;

    // (c) Open 5 distinct threads -> all cached, one fetch each.
    const char* five[] = {"t1", "t2", "t3", "t4", "t5"};
    for (const auto* id : five) CHECK(!resolve_transcript(app2, client2, id));
    CHECK(client2.getSessionCalls == 5);
    CHECK(app2.transcriptCache.size() == ecs::model::kCacheMaxThreads);

    // Touch t1 so it becomes most-recent; t2 is now the LRU.
    CHECK(resolve_transcript(app2, client2, "t1"));  // hit, no fetch
    CHECK(client2.getSessionCalls == 5);

    // Opening a 6th distinct thread evicts the LRU (t2), still <=5 threads.
    CHECK(!resolve_transcript(app2, client2, "t6"));
    CHECK(client2.getSessionCalls == 6);
    CHECK(app2.transcriptCache.size() == ecs::model::kCacheMaxThreads);
    CHECK(!app2.transcriptCache.contains("t2"));  // evicted (was LRU)
    CHECK(app2.transcriptCache.contains("t1"));   // touched -> retained
    CHECK(app2.transcriptCache.contains("t6"));   // newest

    // (d) Re-opening the evicted thread (t2) RE-FETCHES (async path intact).
    CHECK(!resolve_transcript(app2, client2, "t2"));  // miss -> fetch
    CHECK(client2.getSessionCalls == 7);
    CHECK(app2.transcriptCache.contains("t2"));

    ecs::model::TranscriptCache hotCache;
    std::set<std::string> open;
    for (int i = 0; i < 8; ++i) {
        api::Session s;
        s.summary.id = "hot-" + std::to_string(i);
        hotCache.put(std::move(s));
        open.insert("hot-" + std::to_string(i));
    }
    const auto hot = hotCache.live_hot_set(open, {"hot-0", "hot-7"});
    CHECK(hot.size() == ecs::model::kCacheMaxThreads);
    CHECK(std::find(hot.begin(), hot.end(), "hot-0") != hot.end());
    CHECK(std::find(hot.begin(), hot.end(), "hot-7") != hot.end());
    CHECK(std::find(hot.begin(), hot.end(), "hot-1") == hot.end());

    // The reader's counts size the same LRU. A smaller bound cuts what the
    // cache already holds, from the old end of each transcript and from
    // the least-recently-used end of the thread list; a larger one admits
    // more from then on without pretending the cut rows came back.
    ecs::model::TranscriptCache sized;
    CHECK(sized.max_threads() == ecs::model::kCacheMaxThreads);
    CHECK(sized.max_messages_per_thread() ==
          ecs::model::kCacheMaxMessagesPerThread);
    const auto transcript = [](const char* id, int messages) {
        api::Session s;
        s.summary.id = id;
        for (int i = 0; i < messages; ++i) {
            api::Message m;
            m.id = std::string(id) + "-" + std::to_string(i);
            s.messages.push_back(m);
        }
        return s;
    };
    sized.set_limits(3, 4);
    sized.put(transcript("a", 10));
    sized.put(transcript("b", 10));
    sized.put(transcript("c", 10));
    CHECK(sized.get("a").has_value());  // b is now least recently used
    sized.put(transcript("d", 10));
    CHECK(sized.size() == 3 && !sized.contains("b"));
    CHECK(sized.peek("d")->messages.size() == 4);
    CHECK(sized.peek("d")->messages.front().id == "d-6");
    CHECK(sized.truncated("d"));

    sized.set_limits(3, 2);
    CHECK(sized.peek("a")->messages.size() == 2);
    CHECK(sized.peek("a")->messages.front().id == "a-8");
    CHECK(sized.peek("d")->messages.size() == 2);
    sized.set_limits(1, 2);
    CHECK(sized.size() == 1 && sized.contains("d"));
    CHECK(sized.live_hot_set({"a", "d"}, {"d"}).size() == 1);

    sized.set_limits(10, 10);
    sized.put(transcript("e", 10));
    CHECK(sized.peek("e")->messages.size() == 10 && !sized.truncated("e"));
    CHECK(sized.peek("d")->messages.size() == 2 && sized.truncated("d"));
    // Even an in-place amendment can't grow an entry past the bound.
    sized.set_limits(10, 3);
    sized.amend("e", [&](api::Session& s) { s = transcript("e", 9); });
    CHECK(sized.peek("e")->messages.size() == 3 && sized.truncated("e"));

    sized.set_limits(0, -4);
    CHECK(sized.max_threads() == 1 && sized.max_messages_per_thread() == 1);
    sized.set_limits(999, 9999);
    CHECK(sized.max_threads() == 20 && sized.max_messages_per_thread() == 500);
}

// ---------------------------------------------------------------------------
// Sidebar scroll list — text/rows must render at ALL scroll offsets (bug fix).
//
// BUG: the sidebar thread list stopped drawing row text/rows past a certain
// scroll offset (rows stayed clickable but invisible). ROOT CAUSE: the sidebar
// scroll panel is a FlexDirection::Column, and preset::ScrollPanel left
// flex_wrap at its afterhours DEFAULT of FlexWrap::Wrap. The sidebar puts MANY
// direct children in that panel (folder heads + 90+ chat rows); once their
// stacked height exceeds the viewport, a WRAPPING column wraps the overflow
// into a SECOND column at x += column-width — i.e. off the right edge of the
// sidebar, where the scroll viewport's scissor clips it away. So only the first
// viewport-height of rows ever drew; everything past content-Y ≈ viewport
// height laid out (and stayed hit-testable) in a clipped-out column, looking
// "empty" once scrolled. FIX: force FlexWrap::NoWrap on the sidebar scroll
// panel so every child stacks in ONE column and the scroll offset simply slides
// the whole list.
//
// This test reproduces the layout at the engine level (no graphics needed —
// autolayout is pure geometry): it builds a Column scroll panel with far more
// tall rows than fit the viewport, runs afterhours' real autolayout, and
// asserts EVERY row stacks in a single column (same computed X, monotonically
// increasing Y). Under the old Wrap default this fails — later rows get a
// different (wrapped) X and a Y that resets — which is exactly the invisible-
// row bug. It then checks that at a non-zero scroll offset, the rows whose
// scroll-adjusted Y lands inside the viewport have valid on-screen positions
// (i.e. they'd be drawn), proving text renders when scrolled.
// ---------------------------------------------------------------------------
static void test_sidebar_row_manual_order() {
    std::printf("-- sidebar manual row order (drag-to-reorder) --\n");

    // Four threads in activity order, newest first — what the sidebar shows
    // with nobody having arranged anything.
    api::SessionSummary a, b, c, d;
    a.id = "a";
    b.id = "b";
    c.id = "c";
    d.id = "d";
    std::vector<const api::SessionSummary*> rows{&a, &b, &c, &d};

    // No manual order: activity order is left exactly as it was.
    ecs::model::apply_row_order(rows, {});
    CHECK(rows[0]->id == "a" && rows[3]->id == "d");

    // A manual order is a PINNED PREFIX, not a re-sort: the named rows come
    // first in the order given, and the rest keep flowing in activity order.
    ecs::model::apply_row_order(rows, {"c", "a"});
    CHECK(rows[0]->id == "c");
    CHECK(rows[1]->id == "a");
    CHECK(rows[2]->id == "b");
    CHECK(rows[3]->id == "d");

    // An order naming a thread that is no longer in this folder is not a
    // problem — it simply pins nothing.
    std::vector<const api::SessionSummary*> rows2{&a, &b};
    ecs::model::apply_row_order(rows2, {"zzz", "b"});
    CHECK(rows2[0]->id == "b");
    CHECK(rows2[1]->id == "a");

    // The drop slot is read off the rendered band's geometry: first row at
    // y=100, 24px rows. Above the band clamps to the first slot, below to the
    // last, and a cursor inside row 2's box lands on slot 2.
    CHECK(ecs::model::compute_row_drop_index(100.0f, 100.0f, 24.0f, 5) == 0);
    CHECK(ecs::model::compute_row_drop_index(60.0f, 100.0f, 24.0f, 5) == 0);
    CHECK(ecs::model::compute_row_drop_index(155.0f, 100.0f, 24.0f, 5) == 2);
    CHECK(ecs::model::compute_row_drop_index(9000.0f, 100.0f, 24.0f, 5) == 4);
    // Degenerate inputs answer rather than divide by zero.
    CHECK(ecs::model::compute_row_drop_index(50.0f, 100.0f, 0.0f, 5) == 0);
    CHECK(ecs::model::compute_row_drop_index(50.0f, 100.0f, 24.0f, 1) == 0);

    // A drop rewrites the prefix: move the last row to the front, to the
    // middle, and onto itself.
    const std::vector<std::string> vis{"a", "b", "c", "d"};
    auto moved = ecs::model::reorder_rows(vis, "d", 0);
    CHECK(moved.size() == 4);
    CHECK(moved[0] == "d" && moved[1] == "a" && moved[2] == "b" &&
          moved[3] == "c");
    auto mid = ecs::model::reorder_rows(vis, "a", 2);
    CHECK(mid[0] == "b" && mid[1] == "c" && mid[2] == "a" && mid[3] == "d");
    auto same = ecs::model::reorder_rows(vis, "b", 1);
    CHECK(same[0] == "a" && same[1] == "b" && same[2] == "c" && same[3] == "d");
    // A row that is not one of these leaves the order alone.
    auto untouched = ecs::model::reorder_rows(vis, "zzz", 0);
    CHECK(untouched == vis);

    // The persisted prefix is bounded: a folder with far more rows than the cap
    // still writes at most kRowOrderMax ids, so a 2000-session folder costs the
    // same to remember as a 20-session one.
    std::vector<std::string> many;
    for (int i = 0; i < 500; ++i) many.push_back("s" + std::to_string(i));
    auto capped = ecs::model::reorder_rows(many, "s400", 0);
    CHECK(capped.size() == ecs::model::kRowOrderMax);
    CHECK(capped[0] == "s400");
    CHECK(capped[1] == "s0");
}

static void test_sidebar_pinned_rows_head_the_list() {
    std::printf("-- pinned threads head the sidebar list --\n");

    // the owner: "pinned threads arent there". docs/sidebar-model.md has said since
    // the model was written that Starred is "user-pinned, pinned to top", and
    // nothing consulted `starred` when ordering the list: a pinned thread sat
    // wherever its last activity put it, wearing a 12px star. There are two
    // things in this codebase called pinned -- this flag, and apply_row_order's
    // PINNED PREFIX above, which is the drag order -- and the one that had a
    // sort was not the one the user pins.
    api::SessionSummary a, b, c, d;
    a.id = "a";
    a.updated_at = 400;
    b.id = "b";
    b.updated_at = 300;
    c.id = "c";
    c.updated_at = 200;
    d.id = "d";
    d.updated_at = 100;

    std::vector<const api::SessionSummary*> rows{&a, &b, &c, &d};
    std::sort(rows.begin(), rows.end(), ecs::model::sidebar_before<>);
    CHECK(rows[0]->id == "a");
    CHECK(rows[3]->id == "d");

    // The oldest thread, pinned, is first -- and the rest keep activity order
    // behind it.
    d.starred = true;
    std::sort(rows.begin(), rows.end(), ecs::model::sidebar_before<>);
    CHECK(rows[0]->id == "d");
    CHECK(rows[1]->id == "a");
    CHECK(rows[2]->id == "b");
    CHECK(rows[3]->id == "c");

    // Two pins are in activity order among THEMSELVES, not in pin order: a pin
    // is a bookmark, and the shelf it makes is still a list of threads.
    b.starred = true;
    std::sort(rows.begin(), rows.end(), ecs::model::sidebar_before<>);
    CHECK(rows[0]->id == "b");
    CHECK(rows[1]->id == "d");
    CHECK(rows[2]->id == "a");
    CHECK(rows[3]->id == "c");

    // It is a STRICT WEAK ORDERING, which is what lets it be a comparator
    // rather than a partition after the sort -- the sidebar partial_sorts to
    // `limit` and leaves the tail arbitrary, so a partition could only order
    // the starred rows it found in that tail by nothing at all. Irreflexive,
    // and antisymmetric across every pair in the set.
    const api::SessionSummary* all[] = {&a, &b, &c, &d};
    for (const auto* x : all) CHECK(!ecs::model::sidebar_before(x, x));
    for (const auto* x : all)
        for (const auto* y : all)
            if (x != y)
                CHECK(ecs::model::sidebar_before(x, y) !=
                      ecs::model::sidebar_before(y, x));

    // Equal age and equal pin still has ONE answer, because the list must not
    // reshuffle for a reason nobody can see.
    api::SessionSummary e, f;
    e.id = "e";
    f.id = "f";
    e.updated_at = f.updated_at = 500;
    CHECK(ecs::model::sidebar_before(&e, &f));
    CHECK(!ecs::model::sidebar_before(&f, &e));

    // And the drag order still wins over the pin, because it is the more
    // specific statement: a dragged row names a POSITION, a pin names a
    // thread. apply_row_order runs after this sort.
    std::vector<const api::SessionSummary*> rows2{&b, &d, &a, &c};
    ecs::model::apply_row_order(rows2, {"c"});
    CHECK(rows2[0]->id == "c");
    CHECK(rows2[1]->id == "b");
    CHECK(rows2[2]->id == "d");
}

static void test_sidebar_scroll_list_single_column() {
    std::printf("test_sidebar_scroll_list_single_column\n");
    using namespace afterhours;
    using namespace afterhours::ui;

    reset_world();

    // Build the scroll panel + N rows as bare UIComponents (what preset +
    // render_chat_row produce structurally: a Column panel holding many
    // fixed-height row children).
    const float kPanelW = 280.f;
    const float kViewportH = 400.f;
    const float kRowH = 24.f;
    const int kRows = 60;  // 60*24 = 1440px >> 400px viewport (forces overflow)

    auto& panelE = EntityHelper::createEntity();
    auto& panel = panelE.addComponent<UIComponent>(panelE.id);
    panel.desired[Axis::X] = pixels(kPanelW);
    panel.desired[Axis::Y] = pixels(kViewportH);
    panel.flex_direction = FlexDirection::Column;
    // THE FIX UNDER TEST: NoWrap keeps every row in one column. (Flip this to
    // FlexWrap::Wrap and the single-column assertions below fail — that's the
    // regression this guards.)
    panel.flex_wrap = FlexWrap::NoWrap;
    // Mark it a scroll view like the real preset::ScrollPanel — autolayout then
    // treats content overflow as expected (suppresses the overflow warn) so the
    // test's own layout doesn't spew warnings, matching the shipped widget.
    panelE.addComponent<HasScrollView>();

    std::vector<EntityID> rowIds;
    std::vector<Entity*> rowEnts;
    for (int i = 0; i < kRows; ++i) {
        auto& rowE = EntityHelper::createEntity();
        auto& row = rowE.addComponent<UIComponent>(rowE.id);
        row.desired[Axis::X] = pixels(kPanelW);
        row.desired[Axis::Y] = pixels(kRowH);
        row.flex_direction = FlexDirection::Row;
        row.flex_wrap = FlexWrap::NoWrap;
        row.parent = panelE.id;
        panel.children.push_back(rowE.id);
        rowIds.push_back(rowE.id);
        rowEnts.push_back(&rowE);
    }

    // Mapping vector indexed by entity id (what AutoLayout expects). Size it to
    // cover every id we created and point each slot at its entity.
    EntityID maxId = panelE.id;
    for (auto id : rowIds) maxId = std::max(maxId, id);
    std::vector<Entity*> mapping(static_cast<size_t>(maxId) + 1, nullptr);
    mapping[static_cast<size_t>(panelE.id)] = &panelE;
    for (size_t i = 0; i < rowIds.size(); ++i)
        mapping[static_cast<size_t>(rowIds[i])] = rowEnts[i];

    window_manager::Resolution rez;
    rez.width = 1100;
    rez.height = 760;
    AutoLayout::autolayout(panel, rez, mapping);

    // (1) SINGLE COLUMN: every row shares the panel's X and never wraps into a
    //     second column. This is the property the NoWrap fix guarantees and the
    //     old Wrap default broke (wrapped rows got x += column-width and were
    //     scissored out — the invisible-rows-when-scrolled bug).
    const float rowX0 = mapping[static_cast<size_t>(rowIds[0])]
                            ->get<UIComponent>()
                            .computed_rel[Axis::X];
    float prevY = -1.f;
    bool allSameX = true;
    bool yMonotonic = true;
    for (auto id : rowIds) {
        const auto& rc = mapping[static_cast<size_t>(id)]->get<UIComponent>();
        if (std::abs(rc.computed_rel[Axis::X] - rowX0) > 0.5f) allSameX = false;
        if (rc.computed_rel[Axis::Y] <= prevY) yMonotonic = false;
        prevY = rc.computed_rel[Axis::Y];
    }
    CHECK(allSameX);    // no wrapped-off-to-the-right column
    CHECK(yMonotonic);  // rows stack straight down, newest math preserved

    // The last row's Y must extend WELL past the viewport (content overflows),
    // proving the rows past the fold are laid out in-column (not piled at the
    // viewport bottom). Old Wrap behavior capped this near the viewport height.
    const float lastY = mapping[static_cast<size_t>(rowIds[kRows - 1])]
                            ->get<UIComponent>()
                            .computed_rel[Axis::Y];
    CHECK(lastY > kViewportH);  // content really overflows
    CHECK(lastY >
          kViewportH * 2.0f);  // and the tail rows sit far down, in-column

    // (2) RENDERS WHEN SCROLLED: at a non-zero scroll offset, a row whose
    //     content-Y falls within [offset, offset+viewport] has a scroll-
    //     adjusted on-screen Y inside the viewport, so its label WOULD be
    //     drawn. (Render subtracts the scroll offset: screenY = Y - offset.)
    //     Pick an offset deep into the list — the exact spot the old bug went
    //     blank — and assert at least a viewport-worth of rows are on-screen.
    const float scrollOffset = 600.f;  // ~row 25; past the old cutoff
    int onScreenRows = 0;
    for (auto id : rowIds) {
        const auto& rc = mapping[static_cast<size_t>(id)]->get<UIComponent>();
        float screenY = rc.computed_rel[Axis::Y] - scrollOffset;
        // A row is on-screen if any part of its [screenY, screenY+rowH] band
        // intersects the viewport [0, viewportH].
        if (screenY + kRowH > 0.f && screenY < kViewportH) ++onScreenRows;
    }
    // A 400px viewport / 24px rows fits ~16 rows; assert a healthy slice draws
    // at this deep offset (would be ZERO past-cutoff rows under the old bug,
    // since they'd all be wrapped off-screen to the right).
    CHECK(onScreenRows >= 12);
}

// ---------------------------------------------------------------------------
// 20) Find operators: an operator only ever REMOVES rows from the search.
//     Asserted against the mock's r1 thread, whose shape is the point — a user
//     ask, then one assistant turn that runs tools and answers twice. The UI
//     side of this (an excluded row is dropped from the tally and from the
//     painting by the same predicate) is
//     tests/ui/find_operators.e2e; here is the meaning of each operator.
// ---------------------------------------------------------------------------
static size_t rows_kept(const api::Session& s, const std::string& query) {
    const auto q = hanabi::find_ops::parse(query);
    size_t kept = 0;
    for (size_t i = 0; i < s.messages.size(); ++i)
        if (hanabi::find_ops::row_matches(s, i, q)) ++kept;
    return kept;
}

// What find may claim while older history is still behind the loaded rows.
//
// The pane's paging flags are the whole input, because they're the whole
// knowledge: the local index tokenizes raw text under a per-session budget,
// so it can neither promise a paintable match in the unloaded part nor rule
// one out. The scripted halves are find_elsewhere_*.e2e -- the prefetch hook
// and the reader's own setting both hold the fixture windowed now, which is
// why this no longer has to carry the positive case alone.
static void test_the_find_bar_says_when_the_thread_is_windowed() {
    std::printf("test_the_find_bar_says_when_the_thread_is_windowed\n");
    using hanabi::find_ops::History;
    using hanabi::find_ops::history_note;
    using hanabi::find_ops::tally_label;
    const auto q = [](const char* text) {
        return hanabi::find_ops::parse(text);
    };

    // Nothing searched, nothing to caveat, however windowed the thread is.
    CHECK(history_note(q(""), true, false) == History::None);
    CHECK(history_note(q("has:tool"), true, false) == History::None);
    CHECK(tally_label(q(""), false, 0, 0, true).empty());

    // A whole thread keeps the plain words. This is the control that keeps
    // the caveat from becoming decoration.
    CHECK(history_note(q("kestrel"), false, false) == History::None);
    CHECK(tally_label(q("kestrel"), true, 0, 0, false) == "no matches");

    // A windowed one says the history wasn't searched, and its zero
    // doesn't claim more than the loaded rows can back.
    CHECK(history_note(q("kestrel"), true, false) == History::Unsearched);
    CHECK(history_note(q("kestrel"), true, true) == History::Loading);
    CHECK(tally_label(q("kestrel"), true, 0, 0, true) == "none loaded");
    // Loaded matches keep their count; the note under the bar is what says
    // the count isn't the thread's yet.
    CHECK(tally_label(q("kestrel"), true, 0, 3, true) == "1 of 3");

    // A malformed operator earns no caveat: find searched nothing, and the
    // hint under the bar owns the slot until the query reads.
    CHECK(history_note(q("is:penguin"), true, false) == History::None);
    CHECK(tally_label(q("is:penguin"), true, 0, 0, true) == "no matches");

    // A well-formed operator over a windowed thread is the case that
    // reported a bare zero from two directions at once.
    CHECK(history_note(q("is:user retry"), true, false) ==
          History::Unsearched);
    CHECK(tally_label(q("is:user retry"), true, 0, 0, true) ==
          "none loaded");
}
static void test_find_operators() {
    std::printf("test_find_operators\n");
    api::MockClient m;
    auto r = m.get_session("r1");
    CHECK(r.ok);
    if (!r.ok) return;
    const api::Session& s = r.value;

    // The text part is what gets searched for; the operator never reaches it.
    CHECK(hanabi::find_ops::parse("backoff has:tool").text == "backoff");
    CHECK(hanabi::find_ops::parse("has:tool backoff").text == "backoff");
    // A query with no operator is passed through untouched, spaces and all —
    // "6 failures" is a real query in this suite.
    CHECK(hanabi::find_ops::parse("6 failures").text == "6 failures");
    // A colon that is not one of ours stays part of the search text.
    CHECK(hanabi::find_ops::parse("http://x").text == "http://x");
    CHECK(!hanabi::find_ops::parse("http://x").invalid);

    // An operator we do not have is refused rather than searched for.
    CHECK(hanabi::find_ops::parse("is:thinking").invalid);
    CHECK(hanabi::find_ops::parse("has:banana").invalid);
    CHECK(!hanabi::find_ops::parse("has:tool").invalid);

    // Every row qualifies when nothing is asked of it.
    CHECK(rows_kept(s, "backoff") == s.messages.size());

    // r1 is one user ask followed by a single assistant turn (assistant, three
    // tool rows, assistant). has:tool keeps the turn, drops the ask.
    CHECK(rows_kept(s, "backoff has:tool") == s.messages.size() - 1);
    CHECK(rows_kept(s, "backoff is:user") == 1);
    CHECK(rows_kept(s, "backoff is:assistant") == 2);

    // The tool rows in that turn completed, so the turn is state:completed and
    // is not state:failed. An unknown status is not claimed as any state.
    CHECK(rows_kept(s, "backoff state:completed") == s.messages.size() - 1);
    CHECK(rows_kept(s, "backoff state:failed") == 0);
    CHECK(rows_kept(s, "backoff state:running") == 0);

    // Operators AND together, and no combination can add a row back.
    CHECK(rows_kept(s, "backoff is:user has:tool") == 0);
    CHECK(rows_kept(s, "backoff is:assistant has:tool") == 2);
}

static void test_tab_close_all_reconciles_both_panes() {
    std::printf("test_tab_close_all_reconciles_both_panes\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();
    ecs::model::open_session_in_tab(strip, app, "t1", true, true);
    ecs::model::open_session_in_tab(strip, app, "t4");
    ecs::model::open_session_in_tab(strip, app, "t5");
    app.splitOpen = true;
    app.focusedPane = 1;
    app.panes[0].selectedId = "t4";
    app.panes[0].requestOpenId = "t4";
    app.panes[1].selectedId = "t5";
    app.panes[1].requestOpenId = "t5";

    ecs::model::close_all(strip, app);
    CHECK(strip.tabOrder.empty());
    CHECK(!app.splitOpen);
    CHECK(app.focusedPane == 0);
    CHECK(app.view == ecs::SmartView::Home);
    for (const auto& pane : app.panes) {
        CHECK(pane.selectedId.empty());
        CHECK(pane.requestOpenId.empty());
        CHECK(!pane.openSession.has_value());
    }
}

static void test_tab_strip_verbs_keep_their_promises() {
    std::printf("test_tab_strip_verbs_keep_their_promises\n");
    auto& app = setup_app_with_sessions();
    auto& strip = the_strip();
    namespace M = ecs::model;
    const std::string search = M::surface_tab_id(M::Surface::Search, "ledger");
    M::open_session_in_tab(strip, app, "t1");
    M::open_session_in_tab(strip, app, search);
    M::open_session_in_tab(strip, app, "t4", true, true);
    M::open_session_in_tab(strip, app, "t5");
    M::open_session_in_tab(strip, app, "t6");
    app.searchPanels[search].draft = "ledger draft";
    app.searchPanels[search].seeded = true;
    app.searchPanels[search].kind = 2;

    // A copy takes the Search tab's own state and then edits apart.
    CHECK(M::duplicate_panel_tab(strip, app, search));
    const std::string copy = M::panel_copy_id(search, 2);
    CHECK(app.pane().selectedId == copy);
    CHECK(app.searchPanels[copy].draft == "ledger draft");
    CHECK(app.searchPanels[copy].kind == 2);
    app.searchPanels[copy].draft = "other";
    CHECK(app.searchPanels[search].draft == "ledger draft");
    CHECK(M::tab_label_for(app, copy) == "Search (2)");
    // A conversation and a singleton board have no copy to make.
    CHECK(!M::duplicate_panel_tab(strip, app, "t1"));
    CHECK(!M::duplicate_panel_tab(
        strip, app, M::surface_tab_id(M::Surface::Artifacts)));

    // Shift extends from the anchor, Command toggles, and a selection from
    // another strip can't leak into this one.
    std::vector<std::string> run;
    for (const auto id : strip.tabOrder) {
        auto o = afterhours::EntityHelper::getEntityForID(id);
        if (o.valid() && o->has<ecs::Tab>()) run.push_back(o->get<ecs::Tab>().sessionId);
    }
    strip.selectionAnchorId = run.front();
    M::apply_tab_selection(strip, run, "t5", true, copy);
    CHECK(strip.selectedTabIds.size() == run.size() - 1);
    CHECK(strip.selectionAnchorId == run.front());
    M::apply_tab_selection(strip, run, "t6", false, copy);
    CHECK(strip.selectedTabIds.size() == run.size());
    M::apply_tab_selection(strip, run, "t6", false, copy);
    CHECK(strip.selectedTabIds.size() == run.size() - 1);
    strip.selectedTabIds = {"elsewhere"};
    strip.selectionAnchorId = "elsewhere";
    M::apply_tab_selection(strip, run, "t5", true, copy);
    CHECK(!strip.tab_selected("elsewhere"));

    // Closing the selection spares the pinned tab and ends the selection.
    strip.selectedTabIds = run;
    M::close_selected_tabs(strip, app);
    CHECK(strip.selectedTabIds.empty());
    CHECK(strip.tabOrder.size() == 1);
    CHECK(app.pane().selectedId == "t4");

    // Close All is this strip, banked one tab at a time -- not the
    // whole-window wipe a backend switch needs.
    M::open_session_in_tab(strip, app, "t1");
    M::open_session_in_tab(strip, app, "t5");
    const std::size_t banked = app.layoutDocument.closed.size();
    M::close_all_in_strip(strip, app, "t1");
    CHECK(strip.tabOrder.size() == 1);
    CHECK(app.layoutDocument.closed.size() == banked + 2);
    CHECK(M::reopen_closed(strip, app));
    CHECK(strip.tabOrder.size() == 2);
}

static void test_child_session_enters_bounded_hot_set_and_stays_muted() {
    std::printf("test_child_session_enters_bounded_hot_set_and_stays_muted\n");
    api::MockClient mock;
    const auto children = mock.list_subagents(1);
    CHECK(children.ok);
    CHECK(children.value.size() == 1);
    if (!children.ok || children.value.empty()) return;

    const std::string childId = children.value.front().id;
    const auto child = mock.get_session(childId);
    CHECK(child.ok);
    if (!child.ok) return;

    ecs::model::TranscriptCache cache;
    cache.put(child.value);
    std::set<std::string> open{childId};
    for (const char* id : {"t1", "t2", "t4", "t5", "t6", "t7"}) {
        const auto session = mock.get_session(id);
        CHECK(session.ok);
        if (!session.ok) continue;
        cache.put(session.value);
        open.insert(id);
    }
    const auto hot = cache.live_hot_set(open, {childId});
    CHECK(hot.size() == ecs::model::kCacheMaxThreads);
    CHECK(std::find(hot.begin(), hot.end(), childId) != hot.end());

    using hanabi::notify::Activity;
    const auto before = hanabi::notify::snapshot({{childId, Activity::Other}});
    const std::map<std::string, std::string> titles{
        {childId, children.value.front().title}};
    CHECK(hanabi::notify::transitions(before, {{childId, Activity::Blocked}},
                                      titles, {childId})
              .empty());
}

static void test_session_overlays_reach_both_panes() {
    std::printf("test_session_overlays_reach_both_panes\n");
    CHECK(ecs::AppComponent::kMaxSubagentSessions == 20000);
    auto& app = setup_app_with_sessions();
    api::Session left;
    left.summary.id = "t2";
    api::Session right;
    right.summary.id = "t2";
    app.panes[0].openSession = left;
    app.panes[1].openSession = right;

    const auto revision = app.sessionCatalogRevision;
    app.apply_starred("t2", true);
    CHECK(app.sessionCatalogRevision == revision + 1);
    app.apply_starred("t2", true);
    CHECK(app.sessionCatalogRevision == revision + 1);
    app.apply_archived("t2", true);
    CHECK(app.sessionCatalogRevision == revision + 2);
    app.apply_muted("t2", true);
    CHECK(app.sessionCatalogRevision == revision + 3);
    app.apply_renamed_title("t2", "Renamed in both panes");
    CHECK(app.sessionCatalogRevision == revision + 4);
    app.apply_muted("missing", true);
    CHECK(app.sessionCatalogRevision == revision + 4);
    auto replacement = app.sessions;
    app.replace_sessions(std::move(replacement));
    CHECK(app.sessionCatalogRevision == revision + 5);

    const auto subagentRevision = app.subagentCatalogRevision;
    api::SessionSummary child;
    child.id = "child";
    app.replace_subagent_sessions({child});
    CHECK(app.subagentCatalogRevision == subagentRevision + 1);
    app.apply_renamed_title("child", "Renamed child");
    CHECK(app.subagentCatalogRevision == subagentRevision + 2);
    CHECK(app.subagentSessions.front().title == "Renamed child");
    app.clear_subagent_sessions();
    CHECK(app.subagentCatalogRevision == subagentRevision + 3);
    app.clear_subagent_sessions();
    CHECK(app.subagentCatalogRevision == subagentRevision + 3);
    for (const auto& pane : app.panes) {
        CHECK(pane.openSession->summary.starred);
        CHECK(pane.openSession->summary.archive_override.value_or(false));
        CHECK(pane.openSession->summary.muted);
        CHECK(pane.openSession->summary.title == "Renamed in both panes");
    }
    const auto* summary = app.find_summary("t2");
    CHECK(summary != nullptr);
    if (summary != nullptr) {
        CHECK(summary->starred);
        CHECK(summary->archive_override.value_or(false));
        CHECK(summary->muted);
    }
}

// spec 115: a change is bound to the SESSION it was asked for. Its echo
// landing after the person has moved on -- pane refocused, the tab shown
// elsewhere, or closed -- updates that session where it is still open and
// touches no other pane's session.
static void test_session_tuning_echo_binds_to_its_session_not_the_pane() {
    std::printf("test_session_tuning_echo_binds_to_its_session_not_the_pane\n");
    auto& app = setup_app_with_sessions();
    api::MockClient mock;
    app.splitOpen = true;
    app.panes[0].openSession = mock.get_session("t2").value;
    app.panes[1].openSession = mock.get_session("t9").value;
    app.focusedPane = 0;
    api::SessionOptionsEcho echo;
    echo.model = "claude-sonnet-5";
    echo.effort = "xhigh";

    // The ask was pressed for t2 in pane 0; by the time the echo lands the
    // focus is on pane 1. Only t2 changes.
    app.focusedPane = 1;
    CHECK(app.apply_session_tuning("t2", echo) == 1);
    CHECK(app.panes[0].openSession->model.model_pinned);
    CHECK(app.panes[0].openSession->model.requested == "claude-sonnet-5");
    CHECK(app.panes[0].openSession->model.requested_effort == "xhigh");
    CHECK(!app.panes[1].openSession->model.model_pinned);
    CHECK(app.panes[1].openSession->model.requested_effort.empty());

    // The pane has since switched to another thread: the late echo for t2
    // finds no pane showing it and changes nothing -- not the pane's new
    // session, not the other pane.
    app.panes[0].openSession = mock.get_session("t4").value;
    CHECK(app.apply_session_tuning("t2", echo) == 0);
    CHECK(!app.panes[0].openSession->model.model_pinned);
    CHECK(!app.panes[1].openSession->model.model_pinned);

    // Both panes on the same session: both take it.
    app.panes[1].openSession = mock.get_session("t4").value;
    api::SessionOptionsEcho unset;  // merged layer with nothing pinned
    CHECK(app.apply_session_tuning("t4", unset) == 2);
    CHECK(app.panes[0].openSession->model.requested ==
          app.panes[0].openSession->model.harness_default);
}

int main() {
    std::printf("=== test_e2e ===\n");
    test_list_loads_sorted_and_has_samples();
    test_session_tuning_echo_binds_to_its_session_not_the_pane();
    test_state_model_and_glyphs();
    test_status_glyph_is_one_vocabulary();
    test_brake_refuses_only_what_it_must();
    test_server_archive_stamp_is_adopted();
    test_smart_view_filters();
    test_tab_open_focus_no_duplicate();
    test_tab_preview_keeps_one_slot();
    test_kickoff_opens_new_tab_without_summary();
    test_tab_close_fallback();
    test_tab_close_reconciles_both_panes();
    test_tab_switch_and_close_fallback_supersede_inflight_loads();
    test_split_retarget_supersedes_inflight_work();
    test_load_older_completion_stays_with_origin_pane();
    test_tab_switch_between_open_tabs();
    test_tab_reorder_drop_index();
    test_tab_reorder_moves_and_preserves_active();
    test_tab_reorder_edge_cases();
    test_tab_overflow_width();
    test_tab_visible_span();
    test_tab_scroll_clamp_and_max();
    test_tab_scroll_to_show_active();
    test_tab_wheel_semantics();
    test_tab_drag_across_scrolled_overflow();
    test_tab_close_others();
    test_tab_close_all_reconciles_both_panes();
    test_tab_strip_verbs_keep_their_promises();
    test_child_session_enters_bounded_hot_set_and_stays_muted();
    test_session_overlays_reach_both_panes();
    test_an_aimed_close_of_a_pinned_tab_is_refused_and_lights_the_pin();
    test_pinning_keeps_and_restores_tabs();
    test_thread_links();
    test_backend_agnostic_defaults();
    test_transcript_cache();
    test_sidebar_scroll_list_single_column();
    test_sidebar_row_manual_order();
    test_sidebar_pinned_rows_head_the_list();
    test_find_operators();
    test_the_find_bar_says_when_the_thread_is_windowed();

    std::printf("----------------------------------------\n");
    if (g_failures == 0) {
        std::printf("OK (%d skipped/pending)\n", g_skipped);
        return 0;
    }
    std::printf("%d failure(s), %d skipped\n", g_failures, g_skipped);
    return 1;
}
