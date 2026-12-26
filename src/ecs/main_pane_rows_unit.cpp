// The transcript itself and the rows it lays out -- bubbles, tool
// piles, notices, artifacts and thinking blocks.

// Part of MainPaneSystem, whose declarations and small helpers stay in
// main_pane_system.h. That header was 23,600 lines with every method defined
// inside the class, so the whole main pane was one translation unit: the
// clean build's critical path, and the price of touching anything in it.
// The large render methods live in a handful of units now, grouped by what
// they draw. Small helpers deliberately didn't move, because they're called
// per line and per row and the optimizer should still see through them.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)

#include "main_pane_system.h"

namespace ecs {

void MainPaneSystem::render_transcript(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, Pane& pane, float paneW,
                       float paneH) {
    hanabi::link_globe::ensure_registered();
    const theme::PaneScope paneTheme = pane_theme_scope(pane.selectedId);
    const PaneBuildScope building(pane);
    // No zoom scope here. One used to wrap the whole function, which
    // meant 90% prose also shrank the pane header, the banners, the
    // find bar, the welcome page and every board and search panel
    // beside a sidebar that correctly held still. The reference scales
    // transcript prose, the composer, the question dock and avatars
    // continuously and puts sidebar, tabs, Settings and popovers on a
    // chrome step that 90% clamps to 100, so everything this function
    // draws before the column is chrome and reads the ramp as it
    // stands. The column opens the scope below, once the header is on.
    // No transcript header. The reference app's pane begins at the first message: the
    // tab strip is the only thing above the transcript, and the thread's
    // identity lives in the tab caption. hanabi used to derive a display
    // title here and draw it over a muted age; both are gone for visual
    // parity (the commit message says what that costs a reader).

    if (model::is_reserved_tab(pane.selectedId) && !model::is_new_panel(pane.selectedId) && !model::is_settings_tab(pane.selectedId)) {
        const auto surface = model::surface_of(pane.selectedId);
        // A board whose catalog hasn't landed says so rather than
        // drawing an empty board that looks like an answer.
        if (surface && model::surface_def(*surface).needsCatalog &&
            *surface != model::Surface::Search &&
            app.listState != LoadState::Loaded)
            panel_placeholder(ctx, parent, app, pane.selectedId);
        else if (surface == model::Surface::Welcome)
            render_welcome_pane(ctx, parent, app, pane, paneW, paneH);
        else if (surface == model::Surface::Search)
            render_search_panel(ctx, parent, app, pane.selectedId, paneW, paneH);
        else if (surface == model::Surface::Spaces)
            render_spaces_pane(ctx, parent, app, paneW, paneH);
        else if (surface == model::Surface::Space)
            render_space_pane(ctx, parent, app, pane.selectedId, paneW, paneH);
        else if (surface == model::Surface::Nodes)
            render_nodes_pane(ctx, parent, app, pane_index(app, pane), paneW, paneH);
        else if (surface == model::Surface::Artifacts)
            render_artifacts_pane(ctx, parent, app, paneW, paneH);
        else if (surface == model::Surface::Subagents)
            render_roster_pane(ctx, parent, app, pane.selectedId,
                               pane_index(app, pane), paneW, paneH);
        else if (surface == model::Surface::Browser)
            render_web_panel_pane(ctx, parent, app, pane.selectedId, paneW, paneH);
        else
            panel_placeholder(ctx, parent, app, pane.selectedId);
        return;
    }
    const bool copyIsTarget =
        pane.openSession && (pane.selectedId.empty() ||
                             pane.openSession->summary.id == pane.selectedId);
    if (pane.transcriptState == LoadState::Error) {
        note(ctx, parent, pane.transcriptError, paneW, pane);
        return;
    }
    if (!pane.openSession) {
        // Still fetching: the welcome hero here reads as "nothing here"
        // rather than "not yet". selectedId covers the frames before the
        // loader flips transcriptState; Error already returned above.
        const bool opening = (!pane.selectedId.empty() && !model::is_new_panel(pane.selectedId)) ||
                             pane.transcriptState == LoadState::Loading ||
                             !pane.transcriptLoadingId.empty();
        if (opening) {
            loading_spinner(ctx, parent, "Loading conversation\xe2\x80\xa6");
            return;
        }
        render_chat_welcome(ctx, parent, app, paneW, paneH, pane_index(app, pane));
        return;
    }
    // A copy of the thread being asked for stays on screen under a
    // connecting banner, whether the state calls itself Loading or a
    // revalidate is simply still in flight behind a disk paint. A
    // copy of a different thread isn't this thread's last copy, so
    // that switch keeps the spinner. (The data layer guarantees the
    // fetch and parse are off the UI thread either way.)
    const std::string& openIdNow = pane.openSession->summary.id;
    const auto load = hanabi::transcript_chrome::load_state(
        true, copyIsTarget,
        pane.transcriptState == LoadState::Loading,
        (pane.transcriptPending && pane.transcriptPendingId == openIdNow) ||
            (pane.diskReadPending && pane.diskReadId == openIdNow));
    if (load == hanabi::transcript_chrome::Load::Spinner &&
        pane.transcriptState == LoadState::Loading) {
        loading_spinner(ctx, parent, "Loading conversation\xe2\x80\xa6");
        return;
    }
    renderSessionId_ = pane.openSession->summary.id;
    renderMessages_ = &pane.openSession->messages;

    float refusalH = 0.0f;
    if (load == hanabi::transcript_chrome::Load::Connecting)
        refusalH += connecting_banner(ctx, parent, pane, paneW);
    const AppComponent::TranscriptFetchFailure* fetchFailure =
        copyIsTarget ? app.transcript_fetch_failure(pane.selectedId)
                     : nullptr;
    if (fetchFailure != nullptr)
        refusalH +=
            fetch_failure_banner(ctx, parent, pane, *fetchFailure, paneW);

    // The composer is rendered ONCE at the pane level; paneH here is
    // already the CONTENT height (pane minus composer), so the transcript
    // fills it directly — no local composer reservation.
    const api::Client* replying = app.client_for(pane.selectedId);
    const bool canReply =
        replying && (replying->supports_send() || replying->supports_stream());
    // The 40pt band stacks above the transcript, with no fade below it:
    // content clips at the transcript's own top edge, and find, the
    // scroller and the minimap all aim at that edge.
    constexpr float kHeaderH = hanabi::transcript::kHeaderBandH;
    render_pane_header(ctx, parent, app, pane, paneW);
    // The column, and only the column, at this pane's text factor.
    // Transcript machinery inside it -- stamps, tool rows, folds, cards
    // -- moves with the prose, because the sheets don't class it either
    // way and a card that held still while its own words shrank would
    // read worse than either stated answer. The pane's furniture that
    // happens to be built in here asks for chrome by name: the
    // earlier-history row, the empty transcript and the find bar.
    const hanabi::text_zoom::PointScaleScope zoomScope(
        theme::type::point_scale(), text_zoom(), theme::type::set_point_scale);
    const float listTop = kHeaderH + refusalH;
    float listH = paneH - listTop;
    if (listH < 20.0f) listH = 20.0f;

    // The reading column is solved in the band the scroller -- and the
    // minimap rail, while it shows -- leave behind, then centred in
    // that band with 16pt insets inside it. Solving it against the
    // whole pane and flooring the gutter at 24 put every narrow pane's
    // bubbles 8pt in from where the reference draws them.
    const float findClearance = pane.findOpen ? 33.0f : 0.0f;
    // Measured here, RENDERED further down: the rollup is the first thing
    // in the column, and where row 0 sits under it decides both the
    // anchor conversions and the rail's real extent.
    const float subH = sub_agent_panel_height(app, pane);
    const bool pagingHistory = pane.loadingOlder || pane.requestLoadOlder;
    const float earlierH =
        fetchFailure != nullptr && !pagingHistory
            ? 0.0f
            : hanabi::transcript_chrome::earlier_h(
                  hanabi::transcript_chrome::earlier_state(
                      pane.hasMoreOlder, pane.loadingOlder,
                      pane.requestLoadOlder));
    const float ledgerOriginY =
        kTranscriptScrollPadTop + findClearance + earlierH + subH;
    // The rail decision, made once for the frame from last frame's
    // ledger: the band below reserves its lane and the rail at the end
    // of the build takes the same answer, so they can't disagree. A
    // thread's first frame has no ledger and no rail; the next one has
    // both, which is also the frame its extent is first known.
    const model::TranscriptLedger* lastLedger =
        model::transcript_ledgers().peek(
            view_key(app, pane, pane.openSession->summary.id));
    const float lastExtent =
        lastLedger != nullptr && lastLedger->rows() > 0
            ? ledgerOriginY + lastLedger->total() + lastLedger->slack_below()
            : 0.0f;
    const bool railShown = Settings::get().get_show_minimap() &&
                           hanabi::minimap::rail_shown(paneW, lastExtent, listH);
    const float railW =
        railShown ? hanabi::minimap::kRailW + hanabi::minimap::kRailInset : 0.0f;
    const float band = hanabi::transcript::reading_band(paneW, railW);
    const float column = read_column(band);
    const float kReadCol = std::max(40.0f, column - 2.0f * hanabi::transcript::kReadingInsetSide);
    const float gutter = std::max(0.0f, (band - column) * 0.5f) +
                         hanabi::transcript::kReadingInsetSide;
    const float gutterRight = std::max(0.0f, paneW - gutter - kReadCol);

    auto scrollCfg = preset::ScrollPanel()
            .with_size(ComponentSize{percent(1.0f), pixels(listH)})
            .with_custom_background(theme::panel_bg());
    if (background_pane::preset() != hanabi::background::Preset::Off)
        scrollCfg.with_transparent_bg();
    auto scroll = div(ctx, mk(parent, 2),
        scrollCfg
            // Symmetric gutters center the reading column; a small extra
            // 6px is trimmed on the right for the overlay scrollbar strip.
            // The top inset is the reference app's: its transcript ScrollView pads
            // its content `EdgeInsets(top: 12, leading: 16, bottom: 12,
            // trailing: 16)`, and hanabi's 8 left the first turn sitting
            // 4px high against `ref/02_thread.png` — a constant offset
            // applied to every row in the pane, and worth 1.45 structural
            // points across the turns band on its own.
            .with_padding(Padding{.top = pixels(kTranscriptScrollPadTop + findClearance),
                                  .right = pixels(gutterRight),
                                  .bottom = pixels(kTranscriptScrollPadBottom),
                                  .left = pixels(gutter)})
            .with_debug_name(scroll_name(pane_index(app, pane))));
    // TEMPORARY scroll indicator (afterhours gap upstream a1b9a4b): afterhours has no
    // built-in scrollbar, so paint a thin overlay bar from the panel's live
    // HasScrollView metrics. The 14px right padding above already keeps the
    // reading column clear of the bar's right strip.
    // (scrollbar now drawn by afterhours)
    if (scroll.ent().has<afterhours::ui::UIComponent>())
        widgetViewport_ = scroll.ent().get<afterhours::ui::UIComponent>().rect();
    // A widget measured itself since the last layout. One invalidation,
    // here, rather than a geometry check on every row.
    if (hanabi::chat_widgets::heights_dirty().exchange(false))
        invalidate_item_geometry(-1);
    hanabi::apply_scroll_prefs(scroll.ent());
    // Is this scroll view's offset this thread's? Asked before the
    // empty-transcript return below, because an empty thread still
    // claims the entity and clamps its offset away.
    const bool foreignScroll = model::scroll_view_is_foreign(
        pane.lastTranscriptEntity, pane.lastTranscriptThread,
        static_cast<long long>(scroll.ent().id),
        pane.openSession->summary.id);
    pane.lastTranscriptEntity = static_cast<long long>(scroll.ent().id);
    pane.lastTranscriptThread = pane.openSession->summary.id;
    if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
        auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        sv.scrollbar_thickness = pixels(hanabi::minimap::kScrollbarW);
        theme::Color track = theme::color::to_color(theme::roles().tab_ink);
        track.a = static_cast<unsigned char>(std::lround(0.08 * 255.0));
        sv.scrollbar_track_color = track;
        // The thumb is the stamp at less than half strength, here and
        // in every split or Multiplex pane, because they all draw this
        // one scroll view. At full strength it was the brightest
        // object in a pane whose content only just overflowed, where
        // the thumb stands nearly the whole height; the same thumb in
        // a split only looked quieter because it was shorter.
        theme::Color thumb = theme::color::to_color(theme::roles().stamp);
        thumb.a = static_cast<unsigned char>(std::lround(0.45 * 255.0));
        sv.scrollbar_thumb_color = thumb;
    }

    float colW = std::max(kReadCol, 120.0f);
    // The floor doesn't get to put text under the scrollbar. Cells run
    // narrower than their 140pt floor once the floors stop fitting, and
    // a 120pt column behind a 16pt gutter was wider than some of them.
    colW = std::min(colW, std::max(0.0f, paneW - gutter - gutterRight));
    static const bool emptyTranscriptDemo = [] {
        const char* v = std::getenv("HANABI_EMPTY_TRANSCRIPT_DEMO");
        return v != nullptr && *v != '\0' && std::string_view(v) != "0";
    }();
    if (pane.openSession->messages.empty() && !emptyTranscriptDemo &&
        fetchFailure != nullptr) {
        // The banner above is the answer. Dots may join it while a
        // history retry runs, but neither the empty state nor a
        // second control for the same read gets to contradict it.
        if (pagingHistory)
            earlier_history_row(ctx, scroll.ent(), pane, colW);
        return;
    }
    if (pane.openSession->messages.empty() && !emptyTranscriptDemo &&
        !hanabi::transcript_chrome::shows_empty_transcript(
            pane.openSession->messages.empty(), pane.hasMoreOlder,
            pane.loadingOlder, pane.requestLoadOlder,
            fetchFailure != nullptr)) {
        // History exists behind an empty tail, so the row that owns
        // fetching it is the whole transcript for now -- the dots
        // while the page is on its way, the control if it didn't
        // land. The loader made the ask before this frame drew.
        earlier_history_row(ctx, scroll.ent(), pane, colW);
        return;
    }
    if (pane.openSession->messages.empty() || emptyTranscriptDemo) {
        float emptyH = listH - 22.0f;
        if (emptyH < 96.0f) emptyH = 96.0f;
        auto empty = div(ctx, mk(scroll.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(emptyH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_padding(Padding{.right = pixels(18),
                                      .left = pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("transcript_empty_anchor"));
        div(ctx, mk(empty.ent(), 1),
            ComponentConfig{}
                .with_label(canReply ? "Start this conversation"
                                    : "No messages yet")
                .with_size(ComponentSize{percent(1.0f), pixels(28)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::chrome_points(theme::type::HEADING_PT))
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("transcript_empty_title"));
        div(ctx, mk(empty.ent(), 2),
            ComponentConfig{}
                .with_label(canReply ? "Send a message below to begin."
                                    : "Replies are unavailable for this backend.")
                .with_size(ComponentSize{percent(1.0f), pixels(24)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("transcript_empty_body"));
        return;
    }

    // Fill the available pane width (the owner's ask) rather than capping the
    // reading column — keep a modest side margin so text isn't flush to the
    // scrollbar/edge. A high cap keeps it sane on an ultrawide window; pass
    // it through centered_wrap so the transcript ISN'T re-clamped to the
    // narrower shared reading cap (Home/digest still use the 900 default).
    // Modern-chat reading column: cap the transcript at a comfortable
    // measure and CENTER it in the pane (ChatGPT/Claude/Gemini all do this)
    // instead of letting messages hug the left edge of a wide window with
    // dead space on the right. ~720px keeps assistant prose at a readable
    // ~90-char measure; on a narrow pane it falls back to the full width.
    // The scroll's symmetric gutters (above) already center the reading
    // area to ~720px, so the message column just fills the padded content
    // width. centered_wrap here only stacks the messages (no re-centering).
    Entity& col = centered_wrap(ctx, scroll.ent(), 7777, colW, colW);

    probe_drawn_turns();
    hanabi::text_select::begin_frame();
    render_cache().reset_for_thread(
        view_key(app, pane, pane.openSession->summary.id),
        app.active_pane_count());

    // ledgerOriginY, above, is where row 0 sits in the scroll view's
    // content: under the view's own top padding (which afterhours counts
    // into the content and the scroll range) and the rollup panel. Every
    // conversion between the ledger's y and the view's scroll offset goes
    // through that one number.

    const bool streamingHere =
        app.streamActive &&
        app.streamSessionId == pane.openSession->summary.id &&
        app.streamPhase != AppComponent::StreamPhase::Done;
    const size_t liveIdx = app.streamMsgIndex;
    // A summarization round the collect worker has seen and not yet seen
    // end, for THIS thread. Read off the shared atomics every frame; the
    // divider it draws counts up from the server's anchor.
    const bool compactingHere =
        app.streamCollecting && app.transfer &&
        app.streamPendingSession == pane.openSession->summary.id &&
        app.transfer->compacting.load();

    const auto& msgs = pane.openSession->messages;
    const int n = static_cast<int>(msgs.size());
    hanabi::prof::gauge("transcript.messages", msgs.size());
    const find_ops::Query findQ =
        pane.findOpen ? find_ops::parse(pane.findQuery) : find_ops::Query{};
    static const std::vector<Match> noMatches;
    const std::vector<Match>* matches = &noMatches;
    if (pane.findOpen) {
        hanabi::prof::Scope _pfind("find.collect");
        matches = &collect_matches(pane, *pane.openSession, findQ, colW,
                                   app.findFoldVersion);
        pane.findIndex = hanabi::tab_find::resolve(
            *matches, pane.findCurrent, pane.findIndex, [&](int i) -> std::string {
                if (i < 0 || i >= n) return "i" + std::to_string(i);
                const api::Message& m = msgs[static_cast<std::size_t>(i)];
                if (!m.id.empty()) return m.id;
                if (!m.local_id.empty()) return "local:" + m.local_id;
                return "i" + std::to_string(i);
            }, Settings::get().get_find_newest_first());
    }
    pane.findCount = static_cast<int>(matches->size());

    // ---- Where the reader left off -------------------------------------
    // The first message newer than the stamp saved when this thread was
    // last open. -1 when everything has been seen, or when it has never
    // been opened (a first read is all-new, and marking every message new
    // is noise, not information).
    // Decided ONCE per open and held. A thread opens at its bottom, so
    // arriving at the end is not evidence the reader has read anything —
    // recomputing every frame deleted the line while they were looking at
    // it. Reaching the end advances the persisted stamp for NEXT time; the
    // line on screen stays until the thread is closed and reopened.
    const std::string& openId0 = pane.openSession->summary.id;
    // The mark lives in the ONE bounded per-thread store (ecs/pane_state.h)
    // rather than in a function-local map keyed by session id, which grew
    // an entry per thread ever opened, was never pruned, and could not be
    // counted from outside the function. The reference stays valid for the
    // rest of the frame: unordered_map does not move its elements, and the
    // entry we just touched is the most-recently-used one, so the two
    // touch() calls further down cannot evict it.
    model::PaneState& mark =
        model::pane_states().touch(view_key(app, pane, openId0));
    const int64_t lastRead = Settings::get().get_last_read(openId0);
    const int64_t readSeq = Settings::get().get_read_seq(openId0);
    // Recomputed when the thread is first seen, and again if messages were
    // PREPENDED (load-older shifts every index, so a held index would
    // point at the wrong message).
    // Also recomputed when the persisted stamp changes underneath us. Our
    // OWN advance (reaching the end, below) writes mark.stamp too, so it
    // does not look like an external change and does not delete the line
    // the reader is looking at. Anything else — another window, a test
    // placing the boundary — is a real re-mark and is honoured.
    model::update_unread(mark, msgs, lastRead, pane.transcriptMutation, readSeq);
    const int firstUnread = mark.unreadFirst;
    const int unreadCount = mark.unreadCount;

    // ---- The ledger: one scalar row per message ------------------------
    // Widths, fold state and the rest are facts the ledger compares; a
    // change bumps an epoch, and a row is re-measured when it next enters
    // the window. Nothing here walks the thread (transcript_ledger.h).
    model::LedgerFacts lf;
    lf.column_w = colW;
    lf.show_date_dividers = show_date_dividers();
    lf.show_reasoning = show_reasoning();
    lf.fold_long_messages = fold_long_messages();
    lf.tool_fold_mode = hanabi::fold::to_int(fold_mode());
    lf.compress_runs = Settings::get().get_compress_runs();
    lf.thinking_open_by_default =
        Settings::get().get_thinking_open_by_default();
    lf.deliveries_open_by_default =
        Settings::get().get_deliveries_open_by_default();
    lf.element_table_tools = Settings::get().get_element_table_tools();
    lf.stretch_epoch = app.stretchEpoch;
    lf.unread_first = firstUnread;
    lf.find_open = pane.findOpen;
    lf.find_query = pane.findQuery;
    lf.streaming = streamingHere;
    lf.live_index = liveIdx;
    lf.stream_phase = static_cast<int>(app.streamPhase);
    lf.font_epoch = hanabi::text::font_epoch();
    lf.text_factor = static_cast<float>(text_zoom());
    lf.titles_epoch = app.threadTitlesEpoch;

    const std::string paneKey =
        view_key(app, pane, pane.openSession->summary.id);
    model::TranscriptLedger& led =
        model::transcript_ledgers().slot(paneKey, app.active_pane_count());
    led.counters().reset();

    // The reader's place, read off LAST frame's scroll against LAST
    // frame's geometry, before anything below moves a row: the row under
    // the viewport's top edge and the offset into it, held by message id.
    float scrollYIn = 0.0f;
    float viewH = listH;
    if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
        const auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        scrollYIn = sv.scroll_offset.y;
        // A foreign view's viewport is its neighbour's too; the list
        // height this frame solved is the honest one.
        if (!foreignScroll && sv.viewport_or_zero().y > 1.0f)
            viewH = sv.viewport_or_zero().y;
    }
    const auto id_of = [&](std::size_t i) -> std::string {
        const api::Message& m = msgs[i];
        if (!m.id.empty()) return m.id;
        if (!m.local_id.empty()) return "local:" + m.local_id;
        return "i" + std::to_string(i);
    };
    // Ledger space starts under the sub-agent rollup: a scroll inside the
    // rollup is a negative offset into row 0, never clamped away. A
    // foreign scroll view seeds from this view's parked anchor instead
    // of from pixels another thread left behind; with nothing parked
    // the anchor is empty and a first open's pin decides.
    model::Anchor anchor = foreignScroll
                               ? (mark.haveParkedAnchor ? mark.parkedAnchor
                                                        : model::Anchor{})
                               : led.rows() == 0
                                     ? model::Anchor{}
                                     : led.anchor_at(scrollYIn - ledgerOriginY);

    // Whether a Tool-role message is one the pile loop absorbs: the
    // sequential build consumed spawn, delivery, compaction and one-line
    // events BEFORE testing the role, so a run never starts on one of
    // those, but a run already open swallows a following delivery.
    const auto pile_member = [&](int k) {
        return msgs[k].role == api::Role::Tool && !is_spawn_tool(msgs[k]);
    };
    const auto pile_starter = [&](int k) {
        const auto& m = msgs[k];
        return pile_member(k) && !is_delivery(m) && !is_compaction(m) &&
               !is_artifact(m) && !is_one_line_event(m);
    };
    // The run containing k, as the sequential build would have found it.
    // O(1) per follower: the row before k has been classified already
    // (rows are classified in index order), so "k continues a pile" is
    // one read; only a run's FIRST row walks forward to find its span.
    const auto run_bounds = [&](int k, int& lo, int& hi) -> bool {
        if (k > 0 && k - 1 < static_cast<int>(led.rows())) {
            const model::RowGeom& prev = led.geom(static_cast<std::size_t>(k - 1));
            if (prev.kind == model::RowGeom::ToolPile && pile_member(k)) {
                lo = k - static_cast<int>(prev.hidden ? prev.leadDistance + 1 : 1);
                hi = k + 1;  // the lead's span is the ledger's to extend
                return true;
            }
        }
        if (!pile_starter(k)) return false;
        int e = k;
        while (e + 1 < n && pile_member(e + 1)) ++e;
        lo = k;
        hi = e + 1;
        return hi - lo >= 2;
    };
    const bool threadLive = streamingHere || pane.openSession->summary.state ==
                                                 api::ThreadState::Running;
    const auto stretch_kind = [&](int k) -> hanabi::stretch::Kind {
        using K = hanabi::stretch::Kind;
        const auto& m = msgs[k];
        if (is_spawn_tool(m) || is_artifact(m) || is_element(m)) return K::Boundary;
        if (is_delivery(m)) return K::Wake;
        if (is_compaction(m)) return K::Compaction;
        if (is_one_line_event(m)) return K::Boundary;
        if (m.role == api::Role::Tool) return K::Step;
        if (m.kind == api::EventKind::RunOutcome)
            return (m.run_outcome == "completed" && m.run_note.empty()) ? K::Done : K::Boundary;
        if (is_thinking(m) && !(streamingHere && static_cast<size_t>(k) == liveIdx))
            return K::Thinking;
        return K::Boundary;
    };
    const auto stretch_bounds = [&](int k, int& lo, int& hi) -> bool {
        if (!lf.compress_runs) return false;
        if (!hanabi::stretch::routine(stretch_kind(k))) return false;
        if (k > 0 && k - 1 < static_cast<int>(led.rows())) {
            const model::RowGeom& prev = led.geom(static_cast<std::size_t>(k - 1));
            if (prev.kind == model::RowGeom::Stretch) {
                lo = k - static_cast<int>(prev.hidden ? prev.leadDistance + 1 : 1);
                hi = k + 1;
                return true;
            }
            if (prev.hidden || hanabi::stretch::routine(stretch_kind(k - 1)))
                return false;  // inside a block that did not fold
        }
        if (app.expandedStretches.count(id_of(static_cast<std::size_t>(k))) != 0) return false;
        const hanabi::stretch::Block b = hanabi::stretch::block_at(
            static_cast<std::size_t>(k), static_cast<std::size_t>(n),
            [&](std::size_t j) { return stretch_kind(static_cast<int>(j)); });
        if (!hanabi::stretch::folds(b, static_cast<std::size_t>(n), threadLive)) return false;
        lo = static_cast<int>(b.lo);
        hi = static_cast<int>(b.hi);
        return true;
    };
    const auto classify = [&](std::size_t idx) -> model::RowClass {
        const int i = static_cast<int>(idx);
        const auto& m = msgs[i];
        model::RowClass c;
        if (lf.show_date_dividers && i > 0 && starts_new_day(msgs[i - 1], m))
            c.before += kDateDividerH;
        if (i == firstUnread) c.before += kNewDividerH;
        int lo = 0, hi = 0;
        if (stretch_bounds(i, lo, hi)) {
            c.kind = model::RowGeom::Stretch;
            c.span = static_cast<std::uint32_t>(hi - lo);
            c.hidden = i != lo;
            return c;
        }
        if (lf.compress_runs && app.expandedStretches.count(id_of(idx)) != 0)
            c.before += kStretchOpenHeadH;
        if (is_spawn_tool(m)) { c.kind = model::RowGeom::Spawn; return c; }
        const bool inRun = m.role == api::Role::Tool && run_bounds(i, lo, hi);
        if (inRun) {
            c.kind = model::RowGeom::ToolPile;
            c.span = static_cast<std::uint32_t>(hi - lo);
            c.hidden = i != lo;
            return c;
        }
        if (m.kind == api::EventKind::RunOutcome) {
            c.kind = model::RowGeom::RunOutcome;
            return c;
        }
        if (is_delivery(m)) { c.kind = model::RowGeom::Delivery; return c; }
        if (is_compaction(m)) { c.kind = model::RowGeom::Compaction; return c; }
        if (is_artifact(m)) { c.kind = model::RowGeom::Artifact; return c; }
        if (is_element(m)) { c.kind = model::RowGeom::Element; return c; }
        if (is_one_line_event(m) || m.kind == api::EventKind::Ask) { c.kind = model::RowGeom::Event; return c; }
        if (m.role == api::Role::Tool) { c.kind = model::RowGeom::ToolBlock; return c; }
        const bool live = streamingHere && static_cast<size_t>(i) == liveIdx;
        if (is_thinking(m) && !live) {
            c.kind = model::RowGeom::Thinking;
            c.hidden = !lf.show_reasoning || thinking_is_blank(m);
            return c;
        }
        c.kind = m.role == api::Role::System ? model::RowGeom::System
                                             : model::RowGeom::Bubble;
        c.live = live;
        // A first guess at the body height from the text's LENGTH and
        // its hard lines: lines at ~6.5 px a character over the column,
        // at least one, plus the bubble's padding. Only positions the
        // row until it is measured; never built from -- and not
        // recomputed for a row that has been measured (a streamed token
        // re-classifies the live row every frame).
        if (idx >= led.rows() || !led.geom(idx).everMeasured) {
            const float textW = std::max(120.0f, colW - 120.0f);
            // Hard lines are a floor on the wrapped count; counting them
            // is one pass over the bytes, once per row at index time.
            const float hard = static_cast<float>(
                std::count(m.text.begin(), m.text.end(), '\n') + 1);
            const float chars = static_cast<float>(m.text.size());
            float lines = std::max(hard, std::ceil(chars * 6.5f / textW) + hard * 0.5f);
            if (lines < 1.0f) lines = 1.0f;
            c.estimate = kTurnGapTop + kTurnGapBot + kBubblePadTop + kBubblePadBot +
                         prose_h(static_cast<int>(lines)) + (c.showAuthor ? kAuthorH + kAuthorGap : 0.0f);
        }
        c.showAuthor = (i == 0) ||
                       (msgs[i - 1].role != api::Role::Assistant &&
                        msgs[i - 1].role != api::Role::Tool);
        if (draws_outcome(m, i == n - 1))
            c.after = kRunOutcomeH + kRunOutcomeGapTop + kRunOutcomeGapBot;
        return c;
    };
    const auto measure = [&](std::size_t idx) -> model::RowMeasure {
        const int i = static_cast<int>(idx);
        const auto& m = msgs[i];
        const model::RowGeom& g = led.geom(idx);
        model::RowMeasure r;
        switch (g.kind) {
            case model::RowGeom::Spawn: r.h = spawn_card_height(); break;
            case model::RowGeom::ToolPile:
                r.h = tool_pile_height(app, msgs, i, i + g.span);
                break;
            case model::RowGeom::Stretch: r.h = kStretchHeadH; break;
            case model::RowGeom::ToolBlock: r.h = tool_block_height(app, m); break;
            case model::RowGeom::Delivery:
                r.h = delivery_height(app, m, i, colW);
                r.validLo = colW; r.validHi = colW;
                break;
            case model::RowGeom::Compaction:
                r.h = compaction_height(app, m, i, colW);
                r.validLo = colW; r.validHi = colW;
                break;
            case model::RowGeom::Artifact:
                r.h = artifact_height(m, colW);
                r.validLo = colW; r.validHi = colW;
                break;
            case model::RowGeom::Element:
                r.h = element_height(m, colW);
                r.validLo = colW; r.validHi = colW;
                break;
            case model::RowGeom::Event:
                r.h = m.kind == api::EventKind::Ask ? ask_history_height(m,colW)
                    : m.kind == api::EventKind::Notice ? notice_height(app,m,i,colW)
                    : m.kind == api::EventKind::ForkBoundary ? compaction_row_height()
                    : event_row_height();
                r.validLo=colW; r.validHi=colW; break;
            case model::RowGeom::RunOutcome:
                r.h = kRunOutcomeH + kRunOutcomeGapTop + kRunOutcomeGapBot;
                break;
            case model::RowGeom::Thinking:
                r.h = thinking_height(app, m, i, colW);
                r.validLo = colW; r.validHi = colW;
                break;
            case model::RowGeom::System:
            case model::RowGeom::Bubble:
            default: {
                const SideScale sideScale(m.role == api::Role::User);
                r.h = bubble_height(m, colW, g.live, i, g.showAuthor);
                // Exact at this width only; the per-message render cache
                // underneath serves its own interval on the re-ask.
                r.validLo = colW; r.validHi = colW;
                break;
            }
        }
        return r;
    };
    {
        hanabi::prof::Scope _p("transcript.pass1_measure");
        led.sync(msgs.size(), pane.transcriptMutationLog, lf, classify, id_of);
        // What the scroll view holds besides the rows, so the ledger's
        // clamp is the scroll view's clamp to the pixel: above, the
        // view's own top padding and the rollup panel; below, its bottom
        // padding, the trailing pad, and the round-in-flight divider
        // while it is drawn. afterhours d90db15 (a738f48,
        // measure_scroll_content) counts a scroll view's padding into
        // its content size -- 1ac6db2 summed children only, so the
        // bottom padding could never scroll into view -- and the two
        // numbers here are the view's (:3699-3702).
        led.set_slack_below(kTranscriptScrollPadBottom + kTranscriptBottomPad +
                            (compactingHere ? compaction_row_height() : 0.0f));
        led.set_slack_above(ledgerOriginY);
    }
    // Pin prompt at top keeps its prompts beside the ledger and reads the
    // same mutation log, so a streamed token visits its own row and a
    // quiet frame visits none (sticky_prompt.h). Off, it isn't synced at
    // all; switching it on later finds a stale revision and rebuilds then.
    if (Settings::get().get_pin_prompt_at_top()) {
        const auto before = pane.stickyPromptMemo.stats();
        pane.stickyPromptMemo.sync(pane.openSession->summary.id, msgs,
                                   pane.transcriptMutationLog);
        const auto after = pane.stickyPromptMemo.stats();
        hanabi::prof::tick("sticky_prompt.builds",
                           after.builds - before.builds);
        hanabi::prof::tick("sticky_prompt.rows_visited",
                           after.rows_visited - before.rows_visited);
        hanabi::prof::tick("sticky_prompt.hits", after.hits - before.hits);
    } else {
        pane.stickyScrollPending.reset();
    }
    // A prepend the loader armed an anchor for: the ledger's anchor holds
    // the reader's row by id through the shift, so there is nothing to
    // add to the offset; the flag is consumed so the load-older trigger
    // re-arms.
    const std::string openId = pane.openSession->summary.id;
    if (pane.anchorPending == openId) pane.anchorPending.clear();

    float scrollY = foreignScroll
                        ? ledgerOriginY + led.scroll_for(anchor, viewH)
                        : scrollYIn;
    float totalH = earlierH + subH + led.total();
    if (compactingHere) totalH += compaction_row_height();
    bool s_scrollOverride = false;  // a jump or key replaced the anchor
    if (pane.scrollTopPending && n > 0) {
        anchor.id = id_of(0);
        anchor.row = 0;
        // The start is the top of the column, earlier-history row
        // and all, not row 0 with that row already scrolled away.
        anchor.offset = -ledgerOriginY;
        anchor.bottom = false;
        s_scrollOverride = true;
        pane.scrollTopPending = false;
    }
    // Jump the current match into view: anchor the viewport a third of
    // its height above the message holding the match. Exact regardless
    // of how much of the history above is still estimated.
    if (pane.findScrollPending && !matches->empty() &&
        scroll.ent().has<afterhours::ui::HasScrollView>()) {
        const int target =
            (*matches)[static_cast<size_t>(pane.findIndex)].msg;
        if (target >= 0 && target < n) {
            anchor.id = id_of(static_cast<std::size_t>(target));
            anchor.row = static_cast<std::size_t>(target);
            anchor.offset = -viewH / 3.0f - findClearance;
            s_scrollOverride = true;
        }
        pane.findScrollPending = false;
    }

    // Back to the prompt the strip named. The press held its id, so a
    // mutation in between either still finds that prompt in the memo or
    // drops the jump; it never lands on whatever took the old index.
    if (pane.stickyScrollPending) {
        const model::StickyPrompt want = *pane.stickyScrollPending;
        pane.stickyScrollPending.reset();
        std::optional<std::size_t> target;
        if (want.row < msgs.size() &&
            (want.id.empty() || msgs[want.row].id == want.id ||
             msgs[want.row].local_id == want.id))
            target = want.row;
        else if (!want.id.empty())
            for (const model::StickyPrompt& p :
                 pane.stickyPromptMemo.prompts())
                if (p.id == want.id) target = p.row;
        if (target && *target < msgs.size()) {
            anchor.id = id_of(*target);
            anchor.row = *target;
            anchor.offset = -8.0f;
            anchor.bottom = false;
            s_scrollOverride = true;
        }
    }

    // ---- Open-at-bottom + stay-pinned model -----------------------
    // A conversation opens showing the NEWEST messages (bottom), like every
    // chat app. Then: if the user is AT the bottom, keep them pinned as new
    // messages arrive (streaming or SSE); if they've scrolled UP, leave
    // their position alone (don't yank them down). Tracked per-session with
    // a function-local static so we jump-to-bottom exactly once per open
    // (no AppComponent growth). `wasAtBottom` is computed from LAST frame's
    // metrics (content_size/viewport/offset) captured below.
    // Open-at-bottom + stay-pinned model:
    //   * A thread opened for the FIRST time (new tab) lands at the bottom
    //     (newest message). This is driven by pane.scrollBottomPending, set
    //     ONLY in the new-tab open path (switching to an already-open tab
    //     does NOT set it; that tab seeds from its parked anchor).
    //   * While the reader is following the bottom, keep them pinned as
    //     new messages arrive. A send starting arms that latch once; the
    //     stream itself doesn't hold it.
    //   * If the user scrolled UP, leave their position alone.
    // scrollBottomPending is cleared only once the content has really
    // been laid out. The ledger's bottom is exact before that, but the
    // request costs nothing to hold for the frame, and clearing it late
    // is what keeps a fast switch from dropping another thread's open.
    const std::string curId = pane.openSession->summary.id;
    const bool wantOpenBottom = (pane.scrollBottomPending == curId);

    // ---- Persistent FOLLOW-LATCH (fixes "page doesn't stay at bottom") ---
    // A per-session latch meaning "keep pinned to bottom". It starts TRUE
    // (fresh opens pin to bottom), is broken when the reader scrolls up,
    // and re-arms when they come back to the end — which is robust to the
    // content-growth race a per-frame geometry test loses (a token landing
    // grows contentH while the offset stays put, so `offset + viewH >=
    // contentH - 24` flips FALSE the instant the thing being followed
    // arrives, and following stops one message from the end).
    //
    // The arithmetic is model::step_follow_latch (ecs/follow_latch.h),
    // pulled out of this function because the version that lived here read
    // the reader's intent off `scroll_offset` — the field the EASING
    // writes — instead of `scroll_target`, the field the WHEEL writes, and
    // so re-armed itself on the same frame every wheel notch broke it. The
    // header has the full account; the short version is that the mouse
    // wheel moved a thread exactly zero pixels.
    //
    // Keyed per view (not a single static) so split-view can render two
    // transcripts in one frame without their follow/scroll state clobbering
    // each other, duplicates included.
    model::PaneState& mem =
        model::pane_states().touch(view_key(app, pane, curId));
    model::FollowMemory& latch = seeded_latch(mem);
    // A reference, because the minimap rail below is handed the latch and
    // breaks it when a drag scrubs backwards.
    bool& s_follow = latch.follow;
    float curOffset = 0.0f;
    float contentH = totalH;
    bool contentLaidOut = false;
    bool nearEnd = true;
    if (foreignScroll) {
        // The latch doesn't step against another thread's offset, target
        // or content size: any of the three could break or re-arm it for
        // a gesture this reader never made. Its previous frame resets,
        // and near-the-end is read off the ledger that was just synced.
        latch.prevOffset = latch.prevTarget = latch.prevMaxScroll = -1.0f;
        curOffset = scrollY;
        contentH = ledgerOriginY + led.total() + led.slack_below();
        nearEnd = curOffset + viewH >= contentH - model::kFollowRearmPx;
    } else if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
        const auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        curOffset = sv.scroll_offset.y;
        if (sv.content_size.y > 1.0f) {
            contentH = sv.content_size.y;
            contentLaidOut = true;
        }
        nearEnd = model::step_follow_latch(
                      latch, model::FollowInput{curOffset,
                                                sv.scroll_target.y, viewH,
                                                contentH})
                      .nearEnd;
    }

    // ---- Reading the transcript from the keyboard ----------------------
    // A long thread is a document, and a document scrolls without the
    // mouse. Home/End jump to the ends, Page moves a viewport less a
    // couple of lines of overlap (so the line you were reading is still on
    // screen), and the arrows move a few lines.
    //
    // Suppressed while a text field owns the keyboard: Home and End belong
    // to the caret then, and space belongs to the message being typed.
    // TextInputSystem sets a focused field's is_focused, so anything
    // focused means the composer or the find box is the target.
    if (scroll.ent().has<afterhours::ui::HasScrollView>() &&
        !any_text_field_focused()) {
        auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        const float page = std::max(40.0f, viewH - 2.0f * line_pitch());
        const float step = 3.0f * line_pitch();
        float delta = 0.0f;
        bool jumpTop = false, jumpEnd = false;
        if (hanabi::keys::pressed(hanabi::keys::kPageUp)) delta -= page;
        if (hanabi::keys::pressed(hanabi::keys::kPageDown)) delta += page;
        // Up/Down come from the one owner (arrow_system.h) — the same
        // press also means "walk the composer history" and "move the list
        // cursor", and only one of those may happen per keystroke.
        if (app.arrow == ArrowIntent::Transcript)
            delta += step * static_cast<float>(app.arrowDelta);
        if (hanabi::keys::pressed(hanabi::keys::kHome)) jumpTop = true;
        if (hanabi::keys::pressed(hanabi::keys::kEnd)) jumpEnd = true;

        if (jumpTop || jumpEnd || delta != 0.0f) {
            if (jumpEnd) {
                // Handled by the bottom pin below (the latch re-arms).
            } else {
                const float want = jumpTop ? 0.0f : sv.scroll_offset.y + delta;
                anchor = led.anchor_at(want - ledgerOriginY);
                s_scrollOverride = true;
            }
            // Scrolling up by hand means "stop following the bottom", the
            // same as a wheel scroll does; End means "follow again".
            s_follow = jumpEnd;
        }
    }

    // Previous Day and Next Day, for the focused pane alone. The anchor
    // is the first message of the neighbouring local day that has one.
    if (app.requestDayStep != 0 && pane_index(app, pane) == app.focusedPane && n > 0) {
        const int delta = app.requestDayStep;
        app.requestDayStep = 0;
        std::vector<std::int64_t> stamps;
        stamps.reserve(msgs.size());
        for (const auto& m : msgs) stamps.push_back(m.created_at);
        const auto here = led.anchor_at(curOffset - ledgerOriginY);
        const auto target = hanabi::day_jump::target(
            stamps, static_cast<int>(here.row), delta, [](std::int64_t at) {
                const std::time_t t = static_cast<std::time_t>(at);
                std::tm local{};
                localtime_r(&t, &local);
                return static_cast<std::int64_t>(local.tm_year) * 372 +
                       local.tm_mon * 31 + local.tm_mday;
            });
        if (target) {
            anchor.id = id_of(static_cast<std::size_t>(*target));
            anchor.row = static_cast<std::size_t>(*target);
            anchor.offset = 0.0f;
            anchor.bottom = false;
            s_scrollOverride = true;
            s_follow = false;
        }
    }

    // An explicit scroll also breaks the latch here, rather than leaving
    // next frame's step to infer it from the offset drop: that step
    // refuses to break on a shrinking thread, and measuring the rows at
    // the top of a jump can shrink the total by more than the jitter
    // band. The pane then pinned itself back to the bottom one frame
    // after Jump to Start had apparently worked.
    if (s_scrollOverride) s_follow = false;
    // The send's rising edge, read in the scroll path rather than the
    // composer's: this is the frame that knows whether an explicit
    // scroll replaced the anchor first (follow_latch.h).
    model::note_streaming(latch, streamingHere,
                          pane_index(app, pane) == app.streamPaneIndex,
                          s_scrollOverride);
    // Pin to bottom on a first-open, or whenever the follow-latch is
    // engaged (the reader hasn't scrolled up).
    const bool atBottom = s_follow || nearEnd;
    // Find owns the scroll while it is open with a query: the bottom-pin
    // would drag the view back off the match the moment it landed.
    const bool findDriving = pane.findOpen && !findQ.text.empty();
    const bool pinBottom = model::pin_to_bottom(
        {findDriving, s_scrollOverride, wantOpenBottom, s_follow});
    if (pinBottom && n > 0) {
        // Following: a BOTTOM anchor on the last row, resolved after the
        // row is measured this frame, so a token that grows it keeps its
        // bottom on the viewport's bottom edge.
        anchor.id = id_of(static_cast<std::size_t>(n - 1));
        anchor.row = static_cast<std::size_t>(n - 1);
        anchor.offset = led.slack_below();  // the pad (and a row in flight) stay on screen
        anchor.bottom = true;
    }

    // Prefetch a thread taller than the pane on open and again as the
    // reader approaches the top (ui/transcript_chrome.h). The first
    // arm is what gives Home a real start to land on; a thread that
    // fits keeps its resting "Load earlier messages" row instead of
    // fetching the whole history merely because its top is visible.
    if (hanabi::transcript_chrome::should_prefetch(
            pane.hasMoreOlder, pane.loadingOlder, pane.requestLoadOlder,
            hanabi::test_hooks::no_older_prefetch() ||
                !pane.anchorPending.empty(),
            Settings::get().get_load_earlier_automatically(), pinBottom,
            scrollY, viewH,
            ledgerOriginY + led.total() + led.slack_below(),
            wantOpenBottom))
        pane.requestLoadOlder = true;

    // ---- Materialize: exact rows for the viewport, budgeted overscan --
    // Every row that intersects the viewport is measured before it is
    // built; the overscan (half a viewport each side) is measured until
    // the budget runs out; beyond the window a row's estimate positions
    // it and nothing else. Nothing estimated is ever built or hit. A
    // pending-glide overscan was tried here and bought a tenth of the
    // built rows for a wheel that could no longer reach the top of a
    // thread, because anchor_at searches forward for an exact row.
    const float overscanPx = viewH * 0.5f;
    model::LedgerWindow win;
    {
        hanabi::prof::Scope _p("transcript.materialize");
        constexpr std::size_t kOverscanBudget = 64;
        if (n > 0)
            win = led.materialize(anchor, viewH, overscanPx,
                                  kOverscanBudget, measure);
        // The frames that indexed the thread (an open, a load-older)
        // also proportion its unvisited rows by what the visited ones
        // measured: one more scalar pass on a frame that is O(N) anyway.
        if (n > 0 && led.counters().reindexed > 0) led.recalibrate_estimates();
        // HANABI_LEDGER_EAGER=1: the planted regression for
        // scripts/viewport_bound_gate.sh --selftest -- measure every row
        // every frame, the shape this ledger replaced. The gate must
        // fail on it, or the gate proves nothing.
        static const bool eager = [] {
            const char* v = std::getenv("HANABI_LEDGER_EAGER");
            return v && *v && std::string_view(v) != "0";
        }();
        if (eager)
            for (std::size_t r = 0; r < led.rows(); ++r)
                if (!led.geom(r).hidden) led.set_measure(r, measure(r));
    }
    const float ledgerH = led.total();
    totalH = earlierH + subH + ledgerH;
    if (compactingHere) totalH += compaction_row_height();
    hanabi::prof::gauge("ledger.rows", led.rows());
    // What the thread is made of, for scripts/events_gate.sh (which
    // fails when a fixture drew none of a row kind it measures), read
    // off the ledger's running counts rather than a walk.
    hanabi::prof::gauge("items.total", led.visible_rows());
    hanabi::prof::gauge("items.event", led.kind_count(model::RowGeom::Event));
    hanabi::prof::gauge("items.delivery", led.kind_count(model::RowGeom::Delivery));
    hanabi::prof::gauge("items.spawn", led.kind_count(model::RowGeom::Spawn));
    hanabi::prof::gauge("items.thinking", led.kind_count(model::RowGeom::Thinking));
    // The slope gate's three counters (scripts/perf_transcript_slope.sh),
    // with the ledger's meaning: messages the layout touched this frame,
    // a frame that touched none, and a frame that reindexed.
    hanabi::prof::tick("transcript.item_messages_visited",
                       led.counters().rows_visited + led.counters().rows_classified);
    hanabi::prof::tick(led.counters().rows_measured == 0 &&
                               led.counters().rows_classified == 0
                           ? "transcript.item_index_hit"
                           : "transcript.item_index_rebuild");
    hanabi::prof::tick("ledger.rows_visited", led.counters().rows_visited);
    hanabi::prof::tick("ledger.rows_measured", led.counters().rows_measured);
    hanabi::prof::tick("ledger.rows_classified", led.counters().rows_classified);
    hanabi::prof::tick("ledger.index_updates", led.counters().index_updates);
    hanabi::prof::tick("ledger.reindexed", led.counters().reindexed);
    hanabi::prof::tick("ledger.recalibrated", led.counters().recalibrated);
    hanabi::prof::tick("ledger.rows_built", win.last - win.first);
    hanabi::prof::gauge("ledger.window_rows", win.last - win.first);
    // Worst frame, not the average: a bound is a claim about the maximum.
    // scripts/viewport_bound_gate.sh reads these across thread lengths.
    hanabi::prof::gauge("ledger.frame_visited_max", led.counters().rows_visited);
    hanabi::prof::gauge("ledger.frame_measured_max", led.counters().rows_measured);
    hanabi::prof::gauge("ledger.frame_built_max", win.last - win.first);
    hanabi::prof::gauge("ledger.frame_classified_max",
                        led.counters().classified_beyond_reindex());
    hanabi::prof::gauge("ledger.unfilled_frames", led.counters().unfilled);
    if (!win.filled) hanabi::prof::tick("ledger.unfilled");

    // The scroll, DERIVED from the anchor now that the rows around it are
    // exact: a correction above the reader moved the spacer, not them.
    // The eased target moves by the same correction so a wheel notch in
    // flight keeps gliding.
    if (scroll.ent().has<afterhours::ui::HasScrollView>() && n > 0) {
        auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        const float derived = ledgerOriginY + led.scroll_for(anchor, viewH);
        const float pinned = ledgerOriginY + led.pinned_bottom_top(viewH);
        const model::ScrollWrite write = model::transcript_scroll_write(
            pinBottom, s_scrollOverride || foreignScroll, derived, pinned,
            sv.scroll_offset.y,
            sv.scroll_target.y);
        sv.scroll_offset.y = write.offset;
        hanabi::set_scroll_target_y(sv, write.target);
        if (pinBottom) sv.unbuilt_content_size.y = 0.0f;
        scrollY = write.offset;
    }
    if (hanabi::mprobe::on())
        for (std::size_t r = win.first; r < win.last; ++r)
            if (!led.geom(r).hidden && led.geom(r).kind == model::RowGeom::Bubble)
                hanabi::mprobe::expect("turn#" + std::to_string(r),
                                       led.geom(r).total() - led.geom(r).before -
                                           led.geom(r).after);
    // Paragraph windowing inside a bubble reads these: where the viewport
    // is, with a margin, in content coordinates.
    const float visTop = scrollY - overscanPx;
    const float visBot = scrollY + viewH + overscanPx;

    // ---- Pass 2: one spacer, the window's rows, one spacer. -----------
    auto spacer = [&](int tag, float h) {
        if (h <= 0.0f) return;
        div(ctx, mk(col, 30000 + tag),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("virt_spacer"));
    };
    // NO short-thread bottom anchor. hanabi used to insert a leading spacer
    // of the whole slack so a two-message thread sat just above the
    // composer, chat-log style. The reference app does not: its two-message thread
    // starts directly under the tab strip with the dead space BELOW. The
    // spacer is gone so a short thread top-anchors the way the reference
    // does. (Long threads are unaffected — they never had one.)
    if (fetchFailure == nullptr || pagingHistory)
        earlier_history_row(ctx, col, pane, colW);
    sub_agent_panel(ctx, col, app, pane, colW);
    {
    hanabi::prof::Scope _p2("transcript.pass2_build");
    if (n > 0 && hanabi::switch_probe::enabled() && hanabi::switch_probe::probe().armed() &&
        win.filled) {
        const bool landed = hanabi::switch_probe::probe().end(
            openId0,
            static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count()),
            pointer_state().frame, n, pane.transcriptFromCache);
        if (landed) hanabi::switch_probe::print_open(hanabi::switch_probe::probe().opens().back());
    }
    if (n > 0) {
        spacer(1, led.top_of(win.first));
        float y = earlierH + subH + led.top_of(win.first);
        for (std::size_t r = win.first; r < win.last; ++r) {
            const model::RowGeom& g = led.geom(r);
            if (g.hidden) continue;
            const int i = static_cast<int>(r);
            const auto& m = msgs[i];
            if (lf.show_date_dividers && i > 0 && starts_new_day(msgs[i - 1], m))
                date_divider(ctx, col, i, m.created_at, colW);
            if (i == firstUnread) new_divider(ctx, col, i, unreadCount, colW);
            if (g.kind != model::RowGeom::Stretch && lf.compress_runs &&
                app.expandedStretches.count(id_of(static_cast<std::size_t>(i))) != 0)
                stretch_head(ctx, col, i, msgs, stretch_kind, colW);
            const float top = y + g.before;
            const hanabi::prof::Scope _row(row_zone(g.kind));
            switch (g.kind) {
                case model::RowGeom::Spawn:
                    render_spawn_card(ctx, col, i, m, colW);
                    break;
                case model::RowGeom::ToolPile:
                    tool_pile(ctx, col, i, msgs, i, i + g.span, colW);
                    break;
                case model::RowGeom::Stretch:
                    stretch_row(ctx, col, i, msgs, i, i + g.span, stretch_kind, colW);
                    break;
                case model::RowGeom::ToolBlock:
                    render_tool_block(ctx, col, i, m, colW);
                    break;
                case model::RowGeom::Delivery:
                    render_delivery_row(ctx, col, i, m, app, colW);
                    break;
                case model::RowGeom::Compaction:
                    render_compaction_divider(ctx, col, i, m, app, colW);
                    break;
                case model::RowGeom::Artifact:
                    render_artifact_row(ctx, col, i, m, app, colW);
                    break;
                case model::RowGeom::Element:
                    render_element_row(ctx, col, i, m, colW);
                    break;
                case model::RowGeom::Event:
                    render_event_row(ctx, col, i, m, colW);
                    break;
                case model::RowGeom::RunOutcome:
                    run_outcome_divider(ctx, col, i, m, colW);
                    break;
                case model::RowGeom::Thinking:
                    render_thinking_block(ctx, col, i, m, app, colW);
                    break;
                case model::RowGeom::System:
                case model::RowGeom::Bubble:
                default: {
                    {
                        const SideScale sideScale(m.role == api::Role::User);
                        render_bubble(ctx, col, i, m, colW, g.live,
                                      app.streamPhase, visTop, visBot, top,
                                      g.showAuthor);
                    }
                    if (g.after > 0.0f)
                        run_outcome_divider(ctx, col, i, m, colW);
                    break;
                }
            }
            y += g.total();
        }
        spacer(99999, ledgerH - led.top_of(win.last));
    }
    // The round in flight, at the end of everything durable: the reply it
    // precedes has not begun, so this is where the server's own row would
    // stand. Not a row -- it is not a message and the ledger must not
    // hold it -- but it is real height, counted into totalH above.
    if (compactingHere)
        render_compacting_divider(ctx, col, n, *app.transfer, colW);
    }

    // Mark the thread read once the newest message is actually on screen.
    // Not on open — that would clear the divider you opened the thread to
    // see — and not on a mere scroll-to-bottom either: the stamp only ever
    // advances (Settings::set_last_read enforces it), so the divider
    // survives until the reader has genuinely arrived at the end.
    if (atBottom && n > 0) {
        const int64_t newest = msgs[static_cast<size_t>(n - 1)].created_at;
        // Forward only — scrolling back through a thread must not un-read
        // what you have already seen.
        if (newest > 0 && newest > Settings::get().get_last_read(openId0)) {
            Settings::get().set_last_read(openId0, newest);
            mark.unreadStamp = newest;  // our own write, not a re-mark
        }
        const int64_t newestSeq = hanabi::read_cursor::newest_seq(msgs);
        if (newestSeq > 0 && newestSeq > Settings::get().get_read_seq(openId0)) {
            Settings::get().set_read_seq(openId0, newestSeq);
            mark.unreadSeq = newestSeq;
        }
    }
    if (const int64_t readSeq = Settings::get().get_read_seq(openId0); readSeq > 0) {
        const api::SessionSummary* sum = app.find_summary(openId0);
        auto mirrored = app.readMirrored.find(openId0);
        const int64_t last = mirrored == app.readMirrored.end() ? 0 : mirrored->second;
        if (std::getenv("HANABI_DUMP") && atBottom && last < readSeq)
            std::fprintf(stderr,
                         "read mirror: %s readSeq=%lld newestSeq=%lld lastSeq=%lld sum=%d inbox=%d "
                         "pending=%s\n",
                         openId0.c_str(), static_cast<long long>(readSeq),
                         static_cast<long long>(hanabi::read_cursor::newest_seq(msgs)),
                         static_cast<long long>(sum ? sum->last_seq : -1), sum ? 1 : 0,
                         (app.client_for(openId0) && app.client_for(openId0)->supports_inbox_state()) ? 1 : 0,
                         app.requestReadWrite.c_str());
        if (sum != nullptr && sum->last_seq > 0 && readSeq >= sum->last_seq && last < readSeq &&
            app.requestReadWrite.empty() && app.client_for(openId0) &&
            app.client_for(openId0)->supports_inbox_state()) {
            app.requestReadWrite = openId0;
            app.readMirrored[openId0] = readSeq;
        }
    }

    // Bottom breathing room: a real trailing spacer so the LAST line can be
    // scrolled fully clear of the viewport bottom (and the composer that
    // overlays it). Without this the final message sat flush against / under
    // the edge and couldn't be brought fully into view.
    div(ctx, mk(col, 30000 + 88888),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(kTranscriptBottomPad)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("transcript_bottom_pad"));

    if (pinBottom && scroll.ent().has<afterhours::ui::HasScrollView>()) {
        auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        // No clamp here: the scroll view still holds last frame's content
        // size, and the measure pass after this build clamps against the
        // content this frame laid out. Both fields, so the next frame
        // does not read our own pin back as a gesture — on either of the two signals the latch watches.
        model::note_follow_pinned(latch, sv.scroll_offset.y,
                                  sv.scroll_target.y);
    }
    // Clear the first-open request only once we've pinned against REAL
    // laid-out content (content_size known this frame). Until then keep the
    // request alive so the next frame (which HAS the laid-out height) does
    // the real jump-to-bottom. Guard on curId so a fast switch to another
    // new thread doesn't clear the wrong pending id.
    if (wantOpenBottom && contentLaidOut &&
        pane.scrollBottomPending == curId) {
        pane.scrollBottomPending.clear();
    }

    // The rail. Rendered after the pin above so a click on it wins the
    // frame it happens in, exactly as the jump-to-bottom button does — and
    // so does a drag, which writes the scroll on every frame it is held.
    {
        hanabi::prof::Scope _pm("transcript.minimap");
        // The real extent, in the scroll offset's own space: the pads,
        // the rollup and the find clearance above the rows, and the
        // trailing pad below them. The rail used to map the rows alone
        // against an offset that includes all of it.
        minimap_rail(ctx, parent, scroll.ent(), led, msgs, ledgerOriginY,
                     paneW, listTop, listH,
                     ledgerOriginY + led.total() + led.slack_below(), viewH,
                     scrollY, s_follow, mem.minimapDrag, mem,
                     led.counters().rows_measured != 0 ||
                         led.counters().rows_classified != 0,
                     railShown);
    }

    // Floating "jump to bottom" affordance: a small down-chevron pinned to
    // the bottom-right of the transcript pane, shown only when the user is
    // scrolled UP (not at the bottom) and there's meaningfully more below.
    // Clicking snaps to the newest message. (Rendered on the parent pane,
    // absolutely positioned, above the scroll content.)
    if (!pinBottom && !atBottom && contentH > viewH + 40.0f) {
        jump_to_bottom_button(ctx, parent, scroll.ent(), app, pane, paneW,
                              listTop, listH,
                              ledgerOriginY + led.pinned_bottom_top(viewH));
    }

    // The rail and the jump button may have moved the view this frame, so
    // the strip reads the offset they left rather than the one layout
    // derived before them.
    const float stripScrollY =
        scroll.ent().has<afterhours::ui::HasScrollView>()
            ? scroll.ent().get<afterhours::ui::HasScrollView>().scroll_offset.y
            : scrollY;
    const float stickyH = sticky_prompt_strip(
        ctx, parent, app, pane, led, ledgerOriginY, stripScrollY, listTop,
        gutter, colW);
    if (pane.findOpen)
        find_bar(ctx, parent, app, pane, paneW, pane.findCount, findQ,
                 refusalH + stickyH);
    // Park where this view ended up, after the rail and the jump button
    // have had their say, so a tab switch or a shifted cell can seed
    // from the reader's row rather than from a neighbour's pixels.
    if (n > 0 && scroll.ent().has<afterhours::ui::HasScrollView>()) {
        mem.parkedAnchor = led.anchor_at(
            scroll.ent().get<afterhours::ui::HasScrollView>().scroll_offset.y -
            ledgerOriginY);
        mem.haveParkedAnchor = true;
    }
    hanabi::text_select::end_frame(ctx.mouse.just_pressed);
    // (Composer is rendered once at the pane level — not here.)
    (void)canReply;
}

void MainPaneSystem::message_actions(UIContext<InputAction>& ctx, Entity& turn, Entity& hoverTurn,
                     bool isUser, int index, const std::string& key,
                     const std::string& rawText, int64_t sentAt,
                     bool retryable,
                     const std::string& localId,
                     const std::vector<api::Attachment>& attachments,
                     const std::string& pending,
                     bool live, float paneWidth) {
    model::PaneState* state = message_action_state();
    AppComponent* app = app_singleton();
    Pane* pane = painting_pane();
    const int paneIndex = app && pane ? pane_index(*app, *pane) : 0;
    const std::string paneSuffix = paneIndex == 0 ? "" : "_2";
    const bool copied = recently_copied(key);
    const bool retried = recently_retried(key);
    const bool hovering = ctx.mouse_was_in_subtree(hoverTurn.id) ||
                          hanabi::test_hooks::force_hover("msg:" + key);
    const bool focused = state && state->focusedMessageActionKey == key;
    const api::Message* msg = renderMessages_ && index >= 0 &&
        index < static_cast<int>(renderMessages_->size()) ? &(*renderMessages_)[index] : nullptr;
    const bool raw = msg && raw_message(*msg, index);
    const bool starred = turn_starred_at(index);
    // The verbs wait for the reply to settle: copying or quoting half
    // a sentence isn't a thing the row should offer, but its time is.
    const bool verbs = !live && (copied || retried || hovering || focused || raw);
    auto bar = div(ctx, mk(turn, 8),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(hanabi::transcript::kFooterVerb)})
            .with_margin(Margin{.top = pixels(hanabi::transcript::kFooterGap)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(isUser ? JustifyContent::FlexEnd : JustifyContent::FlexStart)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name("msg_actions" + paneSuffix));
    std::vector<Entity*> verbEnts;
    const auto verb = [&](int id, const std::string& dbg, const char* name,
                          bool active, const std::function<void(RectangleType, theme::Color)>& draw) -> Entity& {
        const theme::Color ink = active ? theme::accent() : stamp_ink(true);
        auto b = div(ctx, mk(bar.ent(), id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(28), pixels(28)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::over_opacity(theme::roles().tab_ink, theme::canvas(), 0.09))
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_on_draw_fg([draw, ink](RectangleType r){ draw(r, ink); })
                .with_debug_name(dbg));
        hanabi::a11y::set_name(b.ent(), name);
        b.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&){});
        verbEnts.push_back(&b.ent());
        return b.ent();
    };
    const auto spacer = [&](int id){
        div(ctx, mk(bar.ent(), id), ComponentConfig{}.with_size(ComponentSize{pixels(28),pixels(28)})
            .with_transparent_bg().with_debug_name("msg_verb_slot"));
    };
    const auto time_row = [&]{
        std::string stamp = pending;
        if (stamp.empty() && show_times()) stamp = fmtutil::footer_time(sentAt);
        if (stamp.empty()) return;
        // The date divider already names the day, so a narrow footer
        // keeps the clock whole instead of clipping "11:36 A" at the
        // pane edge. Verbs on hover take their room first.
        const float avail = paneWidth - ((verbs || starred) ? 116.0f : 0.0f) - 14.0f;
        if (avail < 36.0f) return;
        if (pending.empty() &&
            numeric_text::width(stamp, theme::type::CAPTION_PT, true) > avail)
            stamp = fmtutil::clock_time_12(sentAt);
        const float stampW = std::min(
            avail + 8.0f,
            numeric_text::width(stamp, theme::type::CAPTION_PT, true) + 8.0f);
        auto stampRow = div(
            ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(stampW), pixels(28)})
                .with_margin(isUser ? Margin{.left = pixels(6)}
                                    : Margin{.right = pixels(6)})
                .with_padding(Padding{.left = pixels(4)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("msg_time"));
        numeric_row(ctx, stampRow.ent(), stamp, 28.0f, stamp_ink(),
                    theme::type::CAPTION_PT, true, avail);
    };
    const auto verbs_row = [&]{
        if (!verbs && !starred) return;
        if (verbs) {
            Entity& copy = verb(10,"msg_copy_btn"+paneSuffix, copied?"Copied":"Copy message", copied,
                [](RectangleType r, theme::Color c){ draw_copy_action(r,c); });
            if (copy.get<afterhours::ui::HasClickListener>().down) {
                hanabi::clipboard::set_text(rawText);
                hanabi::test_hooks::record_clipboard_text(rawText);
                record_copied(key);
            }
        } else spacer(10);
        Entity& star = verb(12,"msg_star_btn"+paneSuffix, starred?"Unstar this turn":"Star this turn", starred,
            [](RectangleType r, theme::Color c){
                hanabi::icons::draw_at("star", r.x+r.width*.5f, r.y+r.height*.5f, 10.0f, c); });
        if (star.get<afterhours::ui::HasClickListener>().down && renderMessages_) {
            const std::string_view tk = hanabi::transcript_copy::turn_key_at(*renderMessages_, index);
            if (!tk.empty()) {
                Settings::get().set_turn_starred(renderSessionId_, turn_star_key(tk), !starred);
                if (starred) Settings::get().set_turn_starred(renderSessionId_, std::string(tk), false);
                model::transcript_ledgers().mark_all_dirty();
            }
        }
        if (!verbs) return;
        std::vector<std::string> handles;
        for (const auto& a: attachments) handles.push_back(a.name.empty()?a.media_type:a.name);
        if (hanabi::reply_quote::is_offered(rawText,!handles.empty()) && app && pane && pane->openSession) {
            Entity& q = verb(15,"msg_quote_btn"+paneSuffix,"Quote in composer",false,
                [](RectangleType r, theme::Color c){ draw_quote_action(r,c); });
            if (q.get<afterhours::ui::HasClickListener>().down) {
                if (const auto seed=hanabi::reply_quote::seed(rawText,handles)) {
                    const std::string& draftKey=pane->openSession->summary.id;
                    auto& cs=model::pane_states().touch(model::pane_key(paneIndex,draftKey));
                    cs.replyDraft=*seed+cs.replyDraft;
                    api::disk_cache::save_draft(model::persisted_reply_key(paneIndex,draftKey),cs.replyDraft);
                    cs.persistedReplyDraft=cs.replyDraft;
                    app->focusedPane=paneIndex; app->request_composer_focus();
                }
            }
        }
        if (!isUser && msg) {
            Entity& r = verb(17,"msg_raw_btn"+paneSuffix, raw?"Show rendered message":"Show markdown source", raw,
                [](RectangleType rc, theme::Color c){
                    float cx=rc.x+rc.width*.5f, cy=rc.y+rc.height*.5f;
                    afterhours::draw_line_ex({cx+2,cy-5},{cx-2,cy+5},1.2f,c);
                    afterhours::draw_line_ex({cx-4,cy-3},{cx,cy},1.2f,c);
                    afterhours::draw_line_ex({cx-4,cy+3},{cx,cy},1.2f,c);
                    afterhours::draw_line_ex({cx+4,cy-3},{cx,cy},1.2f,c);
                    afterhours::draw_line_ex({cx+4,cy+3},{cx,cy},1.2f,c);
                });
            if (r.get<afterhours::ui::HasClickListener>().down && app) {
                const std::string rk=raw_key(*msg,index);
                if (raw) app->rawMsgs.erase(rk); else app->rawMsgs.insert(rk);
                invalidate_item_geometry(index);
            }
        }
        if (retryable) {
            Entity& r = verb(20,"msg_retry_btn"+paneSuffix, retried?"Queued":"Retry", retried,
                [](RectangleType rc, theme::Color c){ draw_retry_action(rc,c); });
            if (r.get<afterhours::ui::HasClickListener>().down && app && pane && pane->openSession) {
                app->requestRetrySessionId=pane->openSession->summary.id;
                api::OutgoingMessage retry;
                retry.local_id=localId.empty()?api::attachments::make_local_id():localId;
                retry.text=rawText; retry.attachments=attachments;
                retry.target=api::OutgoingTarget{paneIndex,pane->openSession->summary.id,pane->openSession->summary.id};
                if (!retry.attachments.empty()) retry.auto_retry=false;
                app->requestRetryMessage=std::move(retry); record_retried(key);
            }
        }
    };
    if (isUser) { verbs_row(); time_row(); } else { time_row(); verbs_row(); }
    if (state) {
        bool any=false; for(auto*e:verbEnts) any=any||ctx.has_focus(e->id);
        if (any) state->focusedMessageActionKey=key;
    }
}

void MainPaneSystem::render_message_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    if (!app.messageMenuOpen) return;
    const std::string scope =
        "message:" + app.messageMenuSessionId + "/" + app.messageMenuMessageId;
    if (app.messageMenuNativeScope != scope) {
        if (app.nativeMessageMenu.open())
            hanabi::native_menu::cancel(app.nativeMessageMenu.generation);
        app.nativeMessageMenu.clear();
        app.messageMenuNativeTried = false;
        app.messageMenuNativeScope = scope;
    }
    const api::Session* session = app.session_with_messages(app.messageMenuSessionId);
    const int at = session == nullptr
                       ? -1
                       : hanabi::transcript_copy::index_of(session->messages,
                                                           app.messageMenuMessageId);
    if (at < 0) {
        app.close_message_menu();
        return;
    }
    const api::Message& target = session->messages[static_cast<std::size_t>(at)];

    std::vector<hanabi::surface::MenuItem> items;
    if (!app.messageMenuLinkUrl.empty()) {
        hanabi::surface::MenuItem openLink{"Open Link", "message_menu_open_link", false, false};
        openLink.action_id = "open_link";
        items.push_back(std::move(openLink));
        hanabi::surface::MenuItem copyLink{"Copy Link", "message_menu_copy_link", false, false};
        copyLink.action_id = "copy_link";
        items.push_back(std::move(copyLink));
        items.push_back(hanabi::surface::MenuItem::divider("message_menu_divider_link"));
    }
    if (hanabi::transcript_copy::offers_copy_message(target)) {
        hanabi::surface::MenuItem copyMessage{"Copy Message", "message_menu_copy", false, false};
        copyMessage.action_id = "copy_message";
        items.push_back(std::move(copyMessage));
    }
    hanabi::surface::MenuItem copyTurn{"Copy Turn", "message_menu_copy_turn", false, false};
    copyTurn.action_id = "copy_turn";
    items.push_back(std::move(copyTurn));
    hanabi::surface::MenuItem shareTurn{"Share Turn\xe2\x80\xa6", "message_menu_share_turn", false, false};
    shareTurn.action_id = "share_turn";
    items.push_back(std::move(shareTurn));
    if (!app.menuTableRows.empty()) {
        items.push_back(hanabi::surface::MenuItem::divider("message_menu_divider_table"));
        hanabi::surface::MenuItem copyMd{"Copy Table as Markdown", "message_menu_copy_table_md", false, false};
        copyMd.action_id = "copy_table_md";
        items.push_back(std::move(copyMd));
        hanabi::surface::MenuItem copyTsv{"Copy Table as TSV", "message_menu_copy_table_tsv", false, false};
        copyTsv.action_id = "copy_table_tsv";
        items.push_back(std::move(copyTsv));
    }
    const auto turnSpan = hanabi::transcript_copy::turn_around(session->messages,
                                                               app.messageMenuMessageId);
    const std::string turnId =
        turnSpan.empty() ? app.messageMenuMessageId
                         : session->messages[static_cast<std::size_t>(turnSpan.first)].id;
    const bool turnStarred = (Settings::get().is_turn_starred(app.messageMenuSessionId, turn_star_key(turnId)) || Settings::get().is_turn_starred(app.messageMenuSessionId, turnId));
    items.push_back(hanabi::surface::MenuItem::divider("message_menu_divider_star"));
    hanabi::surface::MenuItem starTurn{turnStarred ? "Unstar Turn" : "Star Turn",
                                       "message_menu_star_turn", false, false};
    starTurn.action_id = turnStarred ? "unstar_turn" : "star_turn";
    items.push_back(std::move(starTurn));

    hanabi::surface::MenuMetrics metrics;
    metrics.width = hanabi::surface::kContextMenuW;
    hanabi::surface::MenuResult result;
    std::string pickedAction;
    if (!app.messageMenuNativeTried) {
        app.messageMenuNativeTried = true;
        hanabi::surface::native_menu_open(app.nativeMessageMenu, scope, "message_menu", items,
                                          app.messageMenuX, app.messageMenuY,
                                          static_cast<long long>(ctx.focus_id));
    }
    if (app.nativeMessageMenu.open()) {
        (void)take_menu_keys(app);
        result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8892, "message_menu",
                                                    app.nativeMessageMenu, scope);
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = app.nativeMessageMenu.action_of(result.activated);
    } else {
        result = hanabi::surface::context_menu(
            ctx, uiRoot, 8892, metrics, app.messageMenuX, app.messageMenuY, "",
            "message_menu", items, app.menuCursor, take_menu_keys(app),
            hanabi::surface::kContextMenuLayer, std::string_view());
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = items[result.activated].action_id;
    }
    if (!pickedAction.empty()) {
        std::string payload;
        if (pickedAction == "open_link") {
            if (!app.messageMenuLinkUrl.empty()) hanabi::links::open(app.messageMenuLinkUrl);
        } else if (pickedAction == "copy_link") {
            payload = app.messageMenuLinkUrl;
        } else if (pickedAction == "copy_message")
            payload = hanabi::transcript_copy::copy_message_payload(session->messages,
                                                                    app.messageMenuMessageId);
        else if (pickedAction == "copy_turn")
            payload = hanabi::transcript_copy::copy_turn_payload(session->messages,
                                                                 app.messageMenuMessageId);
        else if (pickedAction == "copy_table_md")
            payload = hanabi::md_table_ops::to_markdown(app.menuTableRows);
        else if (pickedAction == "copy_table_tsv")
            payload = hanabi::md_table_ops::to_tsv(app.menuTableRows);
        else if (pickedAction == "share_turn") {
            const auto shared = hanabi::share::turn(
                hanabi::transcript_copy::copy_turn_payload(session->messages,
                                                           app.messageMenuMessageId),
                model::web_url_for(app.webBaseUrl, app.messageMenuSessionId),
                model::deep_link_for(app.messageMenuSessionId));
            payload = shared.text;
            app.raise_toast(shared.notice, std::string(), AppComponent::ToastUndo::None);
        } else if (pickedAction == "star_turn" || pickedAction == "unstar_turn") {
            Settings::get().set_turn_starred(app.messageMenuSessionId, turn_star_key(turnId),
                                             pickedAction == "star_turn");
            model::transcript_ledgers().mark_all_dirty();
        }
        if (!payload.empty()) {
            hanabi::clipboard::set_text(payload);
            hanabi::test_hooks::record_clipboard_text(payload);
        }
        app.close_message_menu();
        return;
    }
    if (result.dismissed || result.cancelled) app.close_message_menu();
}

void MainPaneSystem::render_bubble(UIContext<InputAction>& ctx, Entity& parent, int index,
                   const api::Message& m, float paneWidth,
                   bool isLive,
                   AppComponent::StreamPhase streamPhase,
                   float winTop, float winBot,
                   float itemTopY, bool showAuthor) {
    if (m.role == api::Role::System) {
        render_meta_line(ctx, parent, index, m, paneWidth);
        return;
    }
    if (m.role == api::Role::Tool) {
        render_tool_block(ctx, parent, index, m, paneWidth);
        return;
    }
    if (!isLive && draws_no_bubble(m)) return;

    const bool isUser = (m.role == api::Role::User);

    // ---- USER: compact right-aligned muted-grey bubble ----------------
    if (isUser) {
        const UserBox box = user_box(m, paneWidth, isLive, index,
                                     streamPhase);
        const float bubbleW = box.bubbleW;
        const auto& mr = measured(m, box.textW, isLive, index,
                                  streamPhase, /*rich=*/false);
        float bodyH = mr.height;
        // Local-first sync suffix (messaging-style), appended to the body on
        // its own trailing line — a nested 2nd child of the user bubble does
        // NOT render in this afterhours build (verified), and the body-text
        // path is the reliable one. LocalOnly ✓ / Persisting ⋯ / Synced ✓✓ /
        // Failed ⚠. Server-loaded messages (sync==None) get no suffix.
        // Local-first sync suffix (font-safe, inline): a nested 2nd child
        // of the user bubble does NOT render in this afterhours build
        // (verified) and '\n' in a label renders as a space, so we append a
        // short faint status word to the body. This is the local-vs-synced
        // signal the owner asked for (messaging-style, adapted to what renders):
        //   LocalOnly  "· saved locally"  — on this device only
        //   Persisting "· sending…"       — in flight to the server
        //   Synced     "· sent"           — confirmed on the server
        //   Failed     "· not sent"       — held locally, will retry
        std::string userBody = mr.body;
        // The sync state is shown as a real ✓/✓✓ glyph in the bubble's
        // corner (a nested on_draw_fg child, now that gap #28 is fixed) —
        // NOT appended to the body text. See the sync_check child below.
        auto uturn = div(ctx, mk(parent, 200 + index * 10),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(kTurnGapTop),
                                    .right = pixels(0),
                                    .bottom = pixels(kTurnGapBot),
                                    .left = pixels(0)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(hanabi::mprobe::on()
                                     ? ("user_turn#" +
                                        std::to_string(index))
                                     : std::string("user_turn")));
        // A turn is only hit-tested (and so only reports hover) once it
        // carries a listener — see ResolveHitTarget::is_candidate. The
        // listener does nothing; it exists to make the turn hoverable.
        uturn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        uturn.ent().get<afterhours::HasColor>().skip_hover_override = true;
        offer_message_menu(ctx, uturn.ent(), m);
        if (!m.author_name.empty() || !m.author_id.empty())
            div(ctx, mk(uturn.ent(), 6), haloed(ComponentConfig{}
                .with_label(m.author_name.empty() ? m.author_id : m.author_name)
                .with_size(ComponentSize{percent(1.0f), pixels(kAuthorH)})
                .with_margin(Margin{.bottom = pixels(kAuthorGap)})
                .with_transparent_bg().with_custom_text_color(stamp_ink())
                .with_font_size(caption_px()).with_alignment(TextAlignment::Right)
                .with_roundness(0.0f).with_debug_name("user_author")));
        auto row = div(ctx, mk(uturn.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::FlexEnd)
                // Top, not centre: on a tall message the avatar belongs
                // beside the FIRST line, not floating halfway down.
                .with_align_items(AlignItems::FlexStart)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("user_row"));
        // Circular avatar to the LEFT of the bubble. A circle is drawn,
        // not approximated with a fully-rounded box: afterhours' roundness
        // is a fraction of the shorter side, and a 22px square at 0.5 still
        // renders as a squircle at this size.
        div(ctx, mk(row.ent(), 0),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(avatar_d()), pixels(avatar_d())})
                .with_margin(Margin{.top = pixels(kAvatarTop),
                                    .right = pixels(avatar_gap())})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([name = hanabi::reader::choose(
                                     m.author_name,
                                     app_singleton() ? app_singleton()->settings.display_name
                                                     : std::string_view{},
                                     hanabi::reader::local_name()),
                                 factor = static_cast<float>(text_zoom())](RectangleType rc) {
                    draw_user_avatar(rc, name, factor);
                })
                .with_debug_name("user_avatar"));
        const bool queued = m.sync == api::SyncState::LocalOnly ||
                            m.sync == api::SyncState::Failed;
        const bool other = !m.author_name.empty() || !m.author_id.empty();
        auto bubCfg = hanabi::ui::built_config(ComponentConfig{}
                .with_size(ComponentSize{pixels(bubbleW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(queued ? theme::queued_bubble_fill()
                                               : theme::bubble_user_bg())
                .with_padding(Padding{.top = pixels(kBubblePadTop - kBodyPad),
                                      .right = pixels(kBubbleCfgPadX),
                                      .bottom = pixels(kBubblePadBot - kBodyPad),
                                      .left = pixels(kBubbleCfgPadX)})
                .with_corner_radius(kBubbleCorner)
                .with_debug_name("user_bubble"));
        if (other && !queued) bubCfg.with_border(theme::hairline_on(theme::bubble_user_bg()), pixels(1.0f));
        if (queued) bubCfg.with_on_draw_fg([](RectangleType r){
            // A dashed rounded edge, sampled here because a border
            // style can't say dash [3,3] on a radius.
            const theme::Color ink = stamp_ink(true);
            const float rad = 10.0f;
            std::vector<afterhours::vec2> pts;
            auto arc=[&](float cx,float cy,float a0,float a1){
                for(int i=0;i<=12;++i){float a=a0+(a1-a0)*i/12.0f;
                    pts.push_back({cx+std::cos(a)*rad,cy+std::sin(a)*rad});}};
            const float pi=3.14159265f;
            pts.push_back({r.x+rad,r.y}); pts.push_back({r.x+r.width-rad,r.y});
            arc(r.x+r.width-rad,r.y+rad,-pi/2,0);
            pts.push_back({r.x+r.width,r.y+r.height-rad});
            arc(r.x+r.width-rad,r.y+r.height-rad,0,pi/2);
            pts.push_back({r.x+rad,r.y+r.height});
            arc(r.x+rad,r.y+r.height-rad,pi/2,pi);
            pts.push_back({r.x,r.y+rad});
            arc(r.x+rad,r.y+rad,pi,pi*1.5f);
            float carry=0;
            for(std::size_t i=1;i<pts.size();++i){
                float dx=pts[i].x-pts[i-1].x, dy=pts[i].y-pts[i-1].y;
                float len=std::sqrt(dx*dx+dy*dy); if(len<=0) continue;
                float at=0;
                while(at<len){
                    float phase=std::fmod(carry+at,6.0f);
                    float take=std::min(len-at, phase<3?3-phase:6-phase);
                    // A queued turn can stand thousands of lines
                    // tall, and its dashed edge runs the whole way:
                    // only the dashes the window can show get drawn.
                    const float dy0=pts[i-1].y+dy*at/len, dy1=pts[i-1].y+dy*(at+take)/len;
                    if(phase<3 && std::max(dy0,dy1)>=-8.0f && std::min(dy0,dy1)<=hanabi::find_highlight::window_h()+8.0f) afterhours::draw_line_ex(
                        {pts[i-1].x+dx*at/len,pts[i-1].y+dy*at/len},
                        {pts[i-1].x+dx*(at+take)/len,pts[i-1].y+dy*(at+take)/len},1.0f,ink);
                    at+=take;
                }
                carry+=len;
            }
        });
        auto bub = div(ctx, mk(row.ent(), 1), bubCfg);
        const std::string uq = paint_query_for(index);
        // Thread references in what the reader wrote (an @ mention) are
        // drawn by their current titles and read as links that open their
        // thread; the drawn names are in the measurement key, so a rename
        // re-measures.
        std::vector<hanabi::links::Link> ulinks = links_in(userBody);
        add_title_links(userBody, titled_refs_of(m), ulinks);
        // What the reader wrote gets the same inline treatment as a
        // reply: bold is bold, code is mono, emphasis leans, and the
        // quote marker stays literal because the reference keeps it.
        InlineParse uip;
        {
            const hanabi::mention::Titled urefs = titled_refs_of(m);
            uip = parse_flat_body(strip_inline_md(
                urefs.labels.empty() && urefs.text.empty()
                    ? display_source(m)
                    : urefs.text));
            if (uip.visible != userBody) {
                uip = InlineParse{};
                uip.visible = userBody;
                uip.spans.push_back(
                    afterhours::ui::TextSpan{userBody, theme::text_primary()});
                uip.styles.push_back({});
            } else {
                add_inline_links(uip, ulinks);
            }
            colour_links(uip, ulinks);
        }
        const auto uruns = resolved_runs(uip);
        // Line spacing over 100%, a tall message, or code and emphasis
        // in it: the line host (see the assistant path).
        const bool spacedUser =
            line_host_block(count_styled_lines(uip, box.textW)) ||
            uip.needs_line_host();
        const std::string uface = side_face(true);
        auto ucfg = spacedUser
                ? spaced_host_cfg(bodyH, "user_text")
                : hanabi::ui::built_config(ComponentConfig{}
                .with_label(userBody)
                .with_size(ComponentSize{percent(1.0f), pixels(bodyH)})
                .with_line_height(pixels(line_pitch()))
                .with_text_inset(prose_inset_x(), 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::color::to_color(theme::roles().user_ink))
                .with_font_size(theme::type::BODY)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("user_text"));
        if (!spacedUser && !uface.empty())
            ucfg.with_font(uface, theme::type::BODY);
        const auto uep = mk(bub.ent(), spacedUser ? 4 : 2);
        Entity& userEnt = uep.first.get();
        hanabi::control::mark_text_surface(userEnt);
        auto& uld = userEnt.addComponentIfMissing<ecs::LineDrawState>();
        uld.text = userBody;
        uld.query = uq;
        if (const auto* hits = paint_offsets_for(index, 0))
            uld.findOffsets = *hits;
        else
            uld.findOffsets.clear();
        uld.id = userEnt.id;
        uld.lead = spacedUser ? spaced_leading(kBodyPad)
                              : hanabi::find_highlight::Leading{};
        ecs::LineDrawState* uldp = &uld;
        ucfg.with_on_draw_bg([uldp](RectangleType r) {
            hanabi::text_select::draw(uldp->id, r, uldp->text,
                                      uldp->font_px, uldp->lead,
                                      uldp->runs, uldp->line_h);
            if (!uldp->query.empty())
                hanabi::find_highlight::draw(
                    r, uldp->text, uldp->query, uldp->font_px,
                    &uldp->findOffsets, uldp->lead, uldp->runs,
                    uldp->line_h);
        });
        uld.spans.assign(uip.spans.begin(), uip.spans.end());
        uld.runs.assign(uruns.begin(), uruns.end());
        uld.face = uface;
        uld.line_h = line_pitch();
        uld.font_px = theme::type::BODY;
        if (!spacedUser) ucfg.with_styled_label(uip.styled());
        if (!ulinks.empty()) {
            uld.links = ulinks;
            ucfg.with_on_draw_fg([uldp](RectangleType r) {
                hanabi::links::draw_underlines(
                    r, uldp->text, uldp->links, uldp->font_px,
                    uldp->lead, uldp->spans, uldp->face, uldp->line_h,
                    uldp->runs);
            });
        } else if (!uld.links.empty()) {
            uld.links.clear();
        }
        auto uEl = div(ctx, uep, ucfg);
        if (spacedUser)
            render_spaced_lines(ctx, uEl.ent(), userBody,
                                uip.spans.empty() ? nullptr : &uip,
                                box.textW, theme::text_primary(), uface,
                                kBodyPad, uruns);
        selectable_text(ctx, uEl.ent(), userBody, theme::type::BODY,
                        uld.lead, uruns, line_pitch());
        link_hotspot(ctx, uEl.ent(), userBody, ulinks, theme::type::BODY,
                     uld.lead, &uld);
        render_attachment_chips(ctx, bub.ent(), m.attachments, box.textW, true);
        if (!isLive) {
            const std::string pending = m.sync == api::SyncState::Persisting ? "Sending\xe2\x80\xa6"
                : m.sync == api::SyncState::Failed ? "Not sent"
                : m.sync == api::SyncState::LocalOnly ? "Queued" : "";
            auto below = div(ctx, mk(uturn.ent(), 7), ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::FlexEnd)
                .with_transparent_bg().with_roundness(0.0f).with_debug_name("user_below"));
            message_actions(ctx, below.ent(), uturn.ent(), true, index,
                            m.id.empty() ? ("msg" + std::to_string(index)) : m.id,
                            m.text, m.created_at,
                            m.sync != api::SyncState::Persisting &&
                                std::all_of(m.attachments.begin(), m.attachments.end(),
                                    [](const api::Attachment& a){ return !a.path.empty(); }),
                            m.local_id, m.attachments, pending, false,
                            paneWidth);
            if (AppComponent* app = app_singleton())
                render_link_strip(ctx, below.ent(), *app, m,
                                  m.id.empty() ? ("msg" + std::to_string(index)) : m.id,
                                  bubbleW);
        }
        return;
    }

    // ---- ASSISTANT: left-aligned bubble -------------------------------
    float textW = asst_text_w(paneWidth);
    const auto& mr = measured(m, textW, isLive, index, streamPhase,
                              /*rich=*/true);
    const int lineCount = mr.line_count;
    AppComponent* app = app_singleton();
    const std::string mkey =
        m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
    const bool expanded = app && app->expandedMsgs.count(mkey) != 0;
    // The SAME predicate the measure pass used (bubble_height ->
    // is_folded), not a second copy of the rule: the two expressions had
    // already drifted apart — is_folded unfolds a message find has a match
    // in, and this copy did not, so a search made the drawn turn shorter
    // than the height every spacer below it was placed from.
    const bool folded = is_folded(m, index, lineCount, isLive);
    // The measured body itself, unless the fold cuts it. Copying every
    // visible reply to draw it was a heap string per message per frame.
    std::string foldedShown;
    if (folded) foldedShown = first_n_lines(mr.body, textW, kFoldLines);
    const std::string& shown = folded ? foldedShown : mr.body;
    const float laneTextW = textW;
    // Words held back whole -- a table header without its separator --
    // leave the bubble with nothing to draw, so the thinking row stands
    // in for them too.
    const bool liveThinking =
        isLive && (streamPhase == AppComponent::StreamPhase::Thinking ||
                   shown.empty());
    const std::string activity = isLive ? live_activity(m) : std::string();
    if (!bare_replies() && m.image_path.empty() && m.attachments.empty()) {
        if (liveThinking) {
            // The row the bubble will actually draw, priced from its own
            // parts (thinking_parts).
            textW = std::min(laneTextW,
                             thinking_parts(app, activity).textW);
        } else {
            // The reader's bubble has memoized its hug for a long time; a
            // reply re-parsed every line of itself every frame to learn
            // the same width. Shown text is the source, so a renamed
            // thread reference or a fold can't be served the old answer.
            const std::string hugKey =
                (m.id.empty() ? ("i" + std::to_string(index)) : m.id) +
                (isLive ? "|ahuglive" : folded ? "|ahugf" : "|ahug") +
                zoom_key();
            if (const auto w = render_cache().hug(hugKey, laneTextW, 0.0f, shown))
                textW = w->text_w;
            else {
                textW = asst_hug_text_w(shown, laneTextW);
                render_cache().put_hug(hugKey, shown, laneTextW, textW, false,
                                       -1.0f, textW);
            }
        }
        if (!liveThinking) {
            if (isLive) {
                // Room for the caret after the last glyph, and for a tool
                // row under a short reply.
                textW = std::min(laneTextW, textW + 8.0f);
                if (!activity.empty())
                    textW = std::max(
                        textW,
                        std::min(laneTextW,
                                 thinking_parts(app, activity).textW));
            }
        }
    }

    auto turn = div(ctx, mk(parent, 200 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kTurnGapTop),
                                .right = pixels(0),
                                .bottom = pixels(kTurnGapBot),
                                .left = pixels(0)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(hanabi::mprobe::on()
                                 ? ("asst_turn#" + std::to_string(index))
                                 : std::string("asst_turn")));
    // Hoverable only because of this listener (ResolveHitTarget skips
    // anything without one); it deliberately does nothing.
    turn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    turn.ent().get<afterhours::HasColor>().skip_hover_override = true;
    offer_message_menu(ctx, turn.ent(), m);

    // Marker row above the body: STATE only, right-aligned, on the first
    // assistant message of a turn (V2 grouping) — continuation fragments
    // suppress it. It used to lead with a relative time; the reference app stamps no
    // turn, so the time is gone and the row exists only when the run has a
    // subtitle or is still arriving. When it has nothing to say it is not
    // emitted at all, and has_author_row is what both the measure and this
    // draw ask so the 18px cannot drift.
    const bool starred = turn_starred_at(index);
    const bool authorRow = has_author_row(m, isLive, showAuthor);
    (void)starred;
    if (authorRow) {
    const std::string ts = turn_meta_text(m, isLive);
    auto arow = div(ctx, mk(turn.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kAuthorH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexStart)
            .with_margin(Margin{.bottom = pixels(kAuthorGap)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("asst_arow"));
    div(ctx, mk(arow.ent(), 2),
        haloed(ComponentConfig{}
            .with_label(ts)
            .with_size(ComponentSize{children(), pixels(kAuthorH)})
            .with_transparent_bg()
            .with_custom_text_color(stamp_ink())
            .with_font_size(caption_px())
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("asst_ts")));
    }  // authorRow
    // Body starts below the turn's top margin + meta row (when shown):
    // cull the body's off-screen line-segments (intra-message
    // virtualization). Must mirror bubble_height's author-row term exactly.
    const float bodyStartY =
        itemTopY + kTurnGapTop +
        (authorRow ? (kAuthorH + kAuthorGap) : 0.0f) + kBubblePadTop;
    // The body lives inside a left-aligned bubble now (the reference draws
    // the assistant's answer on its own dark surface, not as bare column
    // text). Its padding is the same two constants bubble_height adds.
    const bool bare = bare_replies();
    const bool raw = !isLive && raw_message(m, index);
    auto asstCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(bare_replies() ? asst_bubble_w(paneWidth) : textW + 2.0f * kBubbleCfgPadX), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_debug_name("asst_bubble"));
    if (bare) asstCfg.with_transparent_bg().with_roundness(0.0f);
    else asstCfg.with_custom_background(theme::bubble_assistant_bg())
            .with_padding(Padding{.top = pixels(kBubblePadTop),
                                  .right = pixels(kBubbleCfgPadX),
                                  .bottom = pixels(kBubblePadBot),
                                  .left = pixels(kBubbleCfgPadX)})
            .with_corner_radius(kBubbleCorner);
    auto asstBubble = div(ctx, mk(turn.ent(), 5), asstCfg);
    // THINKING INDICATOR (the owner: "we are missing these 'in progress, I'm
    // thinking' UI"): while the live turn is still THINKING (no visible
    // tokens yet), show a pulsing accent dot + an italic "Thinking…" label
    // + an elapsed timer, instead of the plain "thinking…" body text. Once
    // real tokens stream in (phase Streaming), fall through to the normal
    // document render so the text takes over.
    if (liveThinking) {
        render_thinking_indicator(ctx, asstBubble.ent(), app, activity);
    } else if (raw) {
        const auto raw_cfg = [](const std::string& words, float h) {
            return hanabi::ui::built_config(ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_line_height(pixels(line_pitch()))
                .with_transparent_bg()
                .with_custom_text_color(theme::color::to_color(theme::roles().bot_ink))
                .with_font("mono", code_font_px())
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                .with_debug_name("asst_raw"));
        };
        const float rawW = bare ? asst_bubble_w(paneWidth) : textW;
        const auto rawLines = afterhours::ui::wrap_text(
            mr.body, text_wrap_width(rawW), "mono", code_font_px());
        if (!line_host_block(rawLines.size())) {
            div(ctx, mk(asstBubble.ent(), 6), raw_cfg(mr.body, mr.height));
        } else {
            // The label dropped lines past its box rather than painting
            // over the footer; the host keeps that ceiling.
            const std::size_t fits = static_cast<std::size_t>(
                std::max(0.0f, mr.height) / line_pitch());
            const std::vector<std::string> shownLines(
                rawLines.begin(),
                rawLines.begin() + static_cast<std::ptrdiff_t>(
                    std::min(rawLines.size(), fits)));
            auto host = div(ctx, mk(asstBubble.ent(), 60),
                            spaced_host_cfg(mr.height, "asst_raw"));
            render_plain_lines(ctx, host.ent(), shownLines,
                               [&](const std::string& ln) {
                                   return raw_cfg(ln, line_pitch());
                               });
        }
    } else {
        // The drawn thread names in this reply, for its lines' links.
        richTitleLabels_ = titled_refs_of(m).labels;
        liveBody_ = isLive;
        render_rich_body(ctx, asstBubble.ent(), shown, textW, winTop,
                         winBot, bodyStartY, paint_query_for(index), index);
        liveBody_ = false;
        richTitleLabels_.clear();
        // Words, then a tool: the row goes under the words rather than
        // replacing them, at the height measured() promised.
        if (isLive && !activity.empty())
            render_thinking_indicator(ctx, asstBubble.ent(), app, activity,
                                      kStreamActivityGap);
    }

    // Inline image (agent surface): if the message carries a decodable
    // local image (e.g. a screenshot the agent produced), render it under
    // the text at column width. A dedicated transparent element (its
    // on_draw_fg fires — unlike a custom-bg div, gap #28) draws the cached
    // texture. Height mirrors bubble_height's image term exactly.
    if (!m.image_path.empty() &&
        hanabi::inline_image::available(m.image_path)) {
        const std::string ip = m.image_path;
        const float imgH =
            hanabi::inline_image::fitted_height(ip, textW);
        div(ctx, mk(asstBubble.ent(), 7),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(textW), pixels(imgH)})
                .with_margin(Margin{.top = pixels(4)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([ip, textW, imgH](RectangleType r) {
                    hanabi::inline_image::draw(ip, r.x, r.y, textW, imgH);
                })
                .with_debug_name("asst_image"));
    }

    render_attachment_chips(ctx, asstBubble.ent(), m.attachments, textW, false);
    if (app && !isLive && !raw &&
        (folded || (expanded && lineCount > kFoldLines))) {
        const int hidden = lineCount - kFoldLines;
        std::string flabel = expanded
                                 ? "Show less"
                                 : ("Show " + std::to_string(hidden) +
                                    " more lines");
        auto fbtn = div(ctx, mk(turn.ent(), 3),
            ComponentConfig{}
                .with_label(flabel)
                .with_size(ComponentSize{children(), pixels(22)})
                .with_margin(Margin{.top = pixels(4)})
                .with_padding(Padding{.top = pixels(2), .right = pixels(11),
                                      .bottom = pixels(2),
                                      .left = pixels(11)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_secondary())
                // A fold label is 10, in chrome rather than at the
                // message face's ratio.
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.35f)
                .with_debug_name("asst_fold_btn"));
        fbtn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (fbtn.ent().get<afterhours::ui::HasClickListener>().down) {
            if (expanded) app->expandedMsgs.erase(mkey);
            else app->expandedMsgs.insert(mkey);
            ++app->findFoldVersion;
            invalidate_item_geometry(index);
        }
    }
    message_actions(ctx, turn.ent(), turn.ent(), false, index, mkey, m.text,
                    m.created_at, false, {}, {}, {}, isLive, paneWidth);
    if (app && !isLive) render_link_strip(ctx, turn.ent(), *app, m, mkey, asst_bubble_w(paneWidth));
    if (app && !isLive && !m.widgets_json.empty())
        render_chat_widgets(ctx, turn.ent(), *app, m, asst_bubble_w(paneWidth));
}

void MainPaneSystem::tool_status_cluster(UIContext<InputAction>& ctx, Entity& parent,
                         const std::string& dur,
                         const std::string& status, float rowW,
                         bool openChip) {
    const float clusterW = tool_status_width(dur, status, openChip);
    if (clusterW <= 0.0f) return;
    // Absolute positions land inside the row's padding, so the row's
    // own 6 and 4 come off again here. Without that the metadata sat
    // flush with the row's right edge and the chip 4pt below centre,
    // in a real pane and in Multiplex alike, because both draw this
    // one cluster.
    auto cluster = div(ctx, mk(parent, 41),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(clusterW), pixels(kToolOpenChipH)})
            .with_absolute_position(rowW - 12.0f - clusterW,
                                    (kToolRowH - kToolOpenChipH) * 0.5f - 4.0f)
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexEnd)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("tool_status_cluster"));
    if (!dur.empty())
        div(ctx, mk(cluster.ent(), 1),
            ComponentConfig{}
                .with_label(dur)
                .with_size(ComponentSize{pixels(std::min(240.0f, theme::text_px_mono(dur, theme::type::mono_points(10.0f)))), pixels(15)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font("mono", theme::type::mono_points(10.0f))
                .with_alignment(TextAlignment::Right)
                // The box is measured in this face, so this only
                // speaks past the 240pt cap: an ellipsis there,
                // rather than a word cut in half.
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("tool_dur"));
    if (!status.empty())
        div(ctx, mk(cluster.ent(), 2),
            ComponentConfig{}
                .with_label(status)
                .with_size(ComponentSize{pixels(theme::text_px_mono(status, theme::type::mono_points(10.0f))), pixels(15)})
                .with_margin(Margin{.left = pixels(dur.empty() ? 0.0f : 6.0f)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font("mono", theme::type::mono_points(10.0f))
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name("tool_status"));
    if (!openChip) return;
    auto chip = div(ctx, mk(cluster.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kToolOpenChipW), pixels(kToolOpenChipH)})
            .with_margin(Margin{.left = pixels(dur.empty() && status.empty() ? 0.0f : 6.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_custom_background(theme::over_opacity(theme::accent(), theme::canvas(), 0.22))
            .with_corner_radius(4.0f)
            .with_debug_name("tool_open_chip"));
    div(ctx, mk(chip.ent(), 1), ComponentConfig{}.with_label("Open")
        .with_size(ComponentSize{pixels(27), pixels(13)})
        .with_text_inset(0.0f, 0.0f).with_transparent_bg()
        .with_custom_text_color(theme::message_link())
        .with_font_size(caption_px()).with_font_weight(theme::type::EMPHASIS)
        .with_alignment(TextAlignment::Left).with_roundness(0.0f)
        .with_debug_name("tool_open_chip_label"));
    div(ctx, mk(chip.ent(), 2), ComponentConfig{}
        .with_size(ComponentSize{pixels(10), pixels(11)})
        .with_transparent_bg().with_roundness(0.0f)
        .with_on_draw_fg([](RectangleType r) {
            hanabi::attachment_chip::draw_icon(
                hanabi::attachment_chip::Kind::Text,
                r.x + r.width * 0.5f, r.y + r.height * 0.5f,
                theme::message_link());
        })
        .with_debug_name("tool_open_chip_icon"));
}

Entity& MainPaneSystem::tool_row(UIContext<InputAction>& ctx, Entity& parent, int idbase,
                 float rowW, bool expandable, bool open,
                 const std::string& command, int count,
                 const std::string& dur, const std::string& status,
                 bool showCount,
                 api::tool_kinds::Kind kind,
                 const api::Message* msg) {
    const bool narration = msg != nullptr && !narration_text(*msg).empty();
    const auto outcome = msg != nullptr
                             ? tool_outcome_of(*msg)
                             : hanabi::status_glyph::Outcome::Unknown;
    const bool live = outcome == hanabi::status_glyph::Outcome::Running;
    // A finished read can be opened; a failed edit has nothing to
    // open, and a command's output is already behind its chevron.
    const bool openChip = msg != nullptr && !narration &&
                          kind == api::tool_kinds::Kind::Read &&
                          outcome == hanabi::status_glyph::Outcome::Completed &&
                          !tool_command(*msg).empty();
    auto head = div(ctx, mk(parent, idbase),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(rowW), pixels(kToolRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(4), .right = pixels(6),
                                  .bottom = pixels(4), .left = pixels(6)})
            .with_custom_background(theme::row_card_fill())
            .with_custom_hover_bg(theme::hover_over(theme::transcript_row_card_on(theme::canvas())))
            .with_cursor(expandable ? afterhours::ui::CursorType::Pointer
                                    : afterhours::ui::CursorType::Default)
            .with_corner_radius(6.0f)
            .with_debug_name("tool_head"));
    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(10), pixels(15)})
            .with_margin(Margin{.right=pixels(6)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([expandable, open](RectangleType r) {
                if (expandable)
                    hanabi::glyph::chevron(r, !open, theme::text_faint(),
                                           3.2f);
            })
            .with_debug_name("tool_chev"));
    // The outcome, in the 11pt slot the reference reserves for it.
    // A running call hasn't got one yet, so the dot grid stands
    // there and the chevron stays where it was: the row still opens,
    // and hiding the one affordance that says so was the old shape's
    // real cost. Under Faces only success changes, to the small smile.
    div(ctx, mk(head.ent(), 6),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(11), pixels(15)})
            .with_transparent_bg()
            .with_margin(Margin{.right = pixels(6)})
            .with_on_draw_fg([outcome, narration, live](RectangleType r) {
                if (narration) return;
                if (live) { draw_streaming_dot(r); return; }
                using O = hanabi::status_glyph::Outcome;
                const theme::Color ink =
                    outcome == O::Failed ? theme::danger()
                    : outcome == O::Completed ? theme::status_review()
                                              : theme::text_faint();
                if (hanabi::status_mark::faces_on() &&
                    hanabi::status_glyph::faces_outcome(outcome)) {
                    hanabi::status_mark::draw_face(
                        hanabi::faces::Face::Smile,
                        r.x + r.width * 0.5f, r.y + r.height * 0.5f,
                        hanabi::status_mark::kFaceH, ink);
                    return;
                }
                hanabi::status_glyph::draw(
                    hanabi::status_glyph::for_outcome(outcome),
                    r.x + r.width * 0.5f, r.y + r.height * 0.5f, 10.0f,
                    ink, theme::transcript_row_card_on(theme::canvas()));
            })
            .with_debug_name(std::string("tool_outcome_") +
                             hanabi::status_glyph::name_of(outcome)));
    // No per-tool type icon. The name already says what the call was,
    // at full ink, and a list or pencil glyph between
    // the outcome and that name only shuffled every subject right.
    // A narration step keeps its mark, because its sentence has no
    // name in front of it to anchor it.
    if (narration)
        div(ctx, mk(head.ent(), 2),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(11), pixels(15)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(6)})
                .with_on_draw_fg([kind](RectangleType rr) {
                    draw_tool_kind(kind, rr, theme::text_faint());
                })
                .with_debug_name("tool_icon" +
                                 api::tool_kinds::debug_suffix(kind)));
    const float leadW = narration ? 50.0f : 33.0f;  // slots and gaps
    // Metadata sheds before the call's name does. The old 44pt floor
    // on the command simply ran the row past a narrow pane, with the
    // absolute cluster painting over whatever survived.
    std::string shownDur = dur, shownStatus = status;
    bool shownChip = openChip;
    const auto fits = [&] {
        return rowW - 12.0f - leadW -
                   tool_status_width(shownDur, shownStatus, shownChip) -
                   8.0f >=
               44.0f;
    };
    if (!fits()) shownChip = false;
    if (!fits()) shownStatus.clear();
    if (!fits()) shownDur.clear();
    const float rightW = tool_status_width(shownDur, shownStatus, shownChip);
    float commandW = std::max(12.0f, rowW - 12.0f - leadW - rightW - 8.0f);
    if (msg != nullptr && narration_text(*msg).empty()) {
        // The reference's header: the tool's name in the code face at
        // 12 semibold, its subject muted at 12 after a dot, 6 between
        // the pieces, then the node as a capsule with 5 either side.
        // The loader registers the chosen code family's weights now,
        // so emphasis doesn't cost the name its face. The subject is a summary, not the copy
        // source -- the expanded call still shows the command in mono
        // -- and setting the summary in mono stretched every space in
        // a shell command until the capsule sat 87pt from where the
        // reference puts it.
        const std::string name = api::tool_kinds::display_name(msg->subtitle);
        const std::string shownName = name.empty() ? std::string("tool") : name;
        // The name is capped to the row and the chip and subject take
        // only what it left. Uncapped, a long tool name beside a node
        // capsule ran the subject's 24pt floor past the status cluster
        // and the pane edge clipped the line mid-word. The measures
        // stay the ones the boxes draw in, so a row with room keeps
        // its exact spacing; the floor belongs to what the subject
        // wants, not to what a narrow row must give it.
        const float nameW = std::min(commandW, std::ceil(theme::text_px_mono(
            shownName, theme::type::code_points(12.0f), theme::type::EMPHASIS)));
        const std::string node = tool_node(*msg);
        const float chipWanted = node.empty() ? 0.0f : std::ceil(theme::text_px_mono(node, theme::type::code_points(10.0f))) + 10.0f;
        const float chipW = chipWanted <= commandW - nameW - 6.0f ? chipWanted : 0.0f;
        std::string subject = tool_command(*msg);
        if (subject == shownName) subject.clear();
        const float subjectW = std::max(0.0f, std::min(commandW - nameW - 6.0f - chipW - (chipW > 0.0f ? 6.0f : 0.0f),
            subject.empty() ? 0.0f
                            : std::max(24.0f, std::ceil(theme::text_px("\xc2\xb7 " + subject, caption_px(12.0f))))));
        div(ctx, mk(head.ent(), 3), ComponentConfig{}.with_label(shownName)
            .with_size(ComponentSize{pixels(nameW), pixels(15)})
            .with_text_inset(0.0f,0.0f).with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_margin(Margin{.right=pixels(subject.empty() ? 0.0f : 6.0f)})
            .with_font("mono", theme::type::code_points(12.0f)).with_font_weight(theme::type::EMPHASIS)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Left).with_roundness(0.0f)
            .with_debug_name("tool_name"));
        if (!subject.empty() && subjectW >= 24.0f) {
            auto subjectCfg = hanabi::ui::built_config(ComponentConfig{}.with_label("\xc2\xb7 " + subject)
                .with_size(ComponentSize{pixels(subjectW), pixels(15)})
                .with_margin(Margin{.right=pixels(6)})
                .with_text_inset(0.0f,0.0f).with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                .with_debug_name("tool_cmd"));
            subjectCfg.with_font_size(caption_px(12.0f));
            div(ctx, mk(head.ent(), 4), subjectCfg);
        }
        if (!node.empty() && chipW > 0.0f)
            div(ctx, mk(head.ent(), 5), ComponentConfig{}.with_label(node)
                .with_size(ComponentSize{pixels(chipW), pixels(15)})
                .with_text_inset(0.0f,0.0f)
                .with_custom_background(theme::over_opacity(theme::accent(), theme::canvas(), 0.22))
                .with_custom_text_color(theme::message_link())
                .with_font("mono", theme::type::code_points(10.0f))
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(7.5f).with_debug_name("tool_node_chip"));
    } else {
    div(ctx, mk(head.ent(), 3),
        ComponentConfig{}
            .with_label(fmtutil::ellipsize(command, 120))
            .with_size(ComponentSize{pixels(commandW), pixels(15)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(caption_px(12.0f))
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("tool_cmd"));
    }
    (void)count; (void)showCount;
    tool_status_cluster(ctx, head.ent(), shownDur, shownStatus, rowW, shownChip);
    return head.ent();
}

Entity& MainPaneSystem::run_header_row(UIContext<InputAction>& ctx, Entity& parent, int idbase,
                       float rowW, bool open, const std::string& text,
                       int64_t at, bool live) {
    (void)live;  // the chevron stays; see below
    auto head = div(ctx, mk(parent, idbase), ComponentConfig{}
        .with_size(ComponentSize{pixels(rowW), pixels(hanabi::transcript::kRunHeaderH)})
        .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
        .with_align_items(AlignItems::Center)
        .with_padding(Padding{.left=pixels(6),.right=pixels(6)})
        .with_transparent_bg()
        .with_custom_hover_bg(theme::over_opacity(theme::roles().tab_ink, theme::canvas(), 0.09))
        .with_corner_radius(6.0f)
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_debug_name("run_head"));
    div(ctx, mk(head.ent(),1), ComponentConfig{}
        .with_size(ComponentSize{pixels(10),pixels(13)})
        .with_margin(Margin{.right=pixels(6)}).with_transparent_bg()
        // Always the chevron, live or not. A run that can fold has to
        // say so, and the rows inside it already carry the dot grids
        // that say it's still going.
        .with_on_draw_fg([open](RectangleType r){
            hanabi::glyph::chevron(r,!open,stamp_ink(true),3.0f);
        }).with_debug_name("run_chev"));
    std::string line = text;
    if (at > 0 && show_times()) {
        const std::string c = fmtutil::clock_time_12(at);
        if (!c.empty()) line += " \xe2\x80\x94 " + c;
    }
    // Full stamp, held over a backdrop. The reference keeps a work
    // sentence at 40% on the flat canvas, and that composite sits near
    // 2.5:1 -- well under the bar its own secondary ink is held to, and
    // in the comparison the header describing the most active thing in
    // the thread was the faintest thing on screen, with the chevron
    // beside it brighter than the words. This is one place not to match
    // a film pixel: the stamp is already the quiet ink, and dimming it
    // again only spends legibility.
    const theme::Color ink = stamp_ink();
    const float summaryW = std::max(12.0f, rowW - 28.0f);
    auto summary = div(
        ctx, mk(head.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(summaryW), pixels(13)})
            .with_padding(Padding{.left = pixels(afterhours::ui::kTextInset)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("run_summary"));
    numeric_row(ctx, summary.ent(), line, 13.0f, ink,
                theme::type::CAPTION_PT, true,
                summaryW - afterhours::ui::kTextInset);
    return head.ent();
}

void MainPaneSystem::tool_pile(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
               const std::vector<api::Message>& msgs, int lo, int hi,
               float paneWidth) {
    const int count = hi - lo - narration_rows(msgs, lo, hi);
    const std::string key = msgs[lo].id.empty()
                                ? ("pile" + std::to_string(keyIndex))
                                : msgs[lo].id;
    AppComponent* app = app_singleton();
    const bool inRun = app && in_open_run(*app, msgs, lo);
    const bool open =
        inRun || (app && tool_is_open(*app, key, pile_result_row(msgs, lo, hi)));

    float rowW = paneWidth;
    auto wrap = div(ctx, mk(parent, 260 + keyIndex * 10),
        ComponentConfig{}.with_size(ComponentSize{pixels(rowW), children()})
            .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.bottom=pixels(kToolRowGap)})
            .with_transparent_bg().with_roundness(0.0f).with_debug_name("tool_pile"));
    hanabi::stretch::Facts f;
    f.runs=1; f.steps=count;
    for(int k=lo;k<hi;++k){
        const auto& m=msgs[k];
        if(tool_failed(m)) ++f.errors;
        if(m.tool_status=="cancelled"||m.tool_status=="canceled") ++f.cancelled;
        if(m.tool_duration_ms>0) f.active_ms+=m.tool_duration_ms;
        else if(tool_live(m)&&m.tool_intent_ms>0) f.active_ms+=std::max<std::int64_t>(0,capture_clock::now()*1000-m.tool_intent_ms);
        if(tool_live(m)){f.streaming=true;f.has_running=true;}
        {const std::int64_t started=m.tool_intent_ms>0?m.tool_intent_ms:m.created_at*1000;
         if(started>0){if(!f.first_ms||started<f.first_ms)f.first_ms=started;
                        if(started>f.last_start_ms)f.last_start_ms=started;}}
        if(m.subtitle=="wait"&&tool_live(m)){auto from=m.tool_intent_ms?m.tool_intent_ms:m.created_at*1000; if(from) f.waiting_ms=capture_clock::now()*1000-from;}
        if(m.created_at>0){ if(!f.span_ms) f.span_ms=m.created_at; }
    }
    if(hi>lo && msgs[hi-1].created_at>msgs[lo].created_at) f.span_ms=(msgs[hi-1].created_at-msgs[lo].created_at)*1000; else f.span_ms=0;
    f.now_ms=capture_clock::now()*1000;
    f.closed=hi<static_cast<int>(msgs.size());
    if (!inRun) {
        Entity& head = run_header_row(ctx, wrap.ent(), 1, rowW, open,
                                      hanabi::stretch::run_line(f), msgs[lo].created_at, f.streaming);
        head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        if (app && head.get<afterhours::ui::HasClickListener>().down) tool_toggle(*app, key, open, keyIndex);
    }
    if (open) {
        auto nest = div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}.with_size(ComponentSize{pixels(rowW), children()})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top=pixels(inRun ? 0.0f : 2.0f)})
                .with_transparent_bg().with_roundness(0.0f).with_debug_name("tool_nest"));
        const float indent = 20.0f;
        const float cardW = rowW - indent;
        for (int k=lo;k<hi;++k) {
            const std::string rkey = tool_row_key(msgs[k], k);
            const bool rowOpen = app && tool_block_expandable(msgs[k]) &&
                                 tool_is_open(*app, rkey, msgs[k]);
            auto card = div(ctx, mk(nest.ent(), 50+k*4), ComponentConfig{}
                .with_size(ComponentSize{pixels(cardW),children()})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.left=pixels(indent),.bottom=pixels(k+1<hi?2.0f:0.0f)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_bg([](RectangleType r){
                    afterhours::draw_rectangle({r.x-10.0f,r.y,2.0f,r.height+2.0f},
                        theme::wash(theme::roles().stamp, hanabi::transcript::kFoldRailOpacity));
                }).with_debug_name("tool_card"));
            Entity& rhead = tool_row(ctx, card.ent(), 1, cardW, tool_block_expandable(msgs[k]), rowOpen,
                     tool_label(msgs[k]), 1, tool_caption(msgs[k]),
                     tool_outcome_of(msgs[k]) == hanabi::status_glyph::Outcome::Cancelled ? "cancelled" : "", false,
                     api::tool_kinds::classify(msgs[k].subtitle), &msgs[k]);
            rhead.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
            if (app && tool_block_expandable(msgs[k]) &&
                rhead.get<afterhours::ui::HasClickListener>().down)
                tool_toggle(*app, rkey, rowOpen, keyIndex);
            if (rowOpen)
                tool_sub_output(ctx, card.ent(), 2, msgs[k], cardW);
        }
    }
}

void MainPaneSystem::tool_sub_output(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const api::Message& m, float rowW) {
    const std::vector<std::string> lines = tool_out_lines(m, kSubOutLines);
    auto panel = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(rowW),
                                     pixels(sub_out_box_h(m))})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_custom_background(backdrop_drawing()
                                        ? theme::wash(theme::code_bg(), theme::tool_code_share())
                                        : theme::code_bg())
            .with_border(theme::border_soft(), pixels(1.0f))
            .with_padding(Padding{.top = pixels(4), .right = pixels(8),
                                  .bottom = pixels(4), .left = pixels(10)})
            .with_margin(Margin{.top=pixels(5)})
            .with_corner_radius(4.0f)
            .with_debug_name("sub_out"));
    // The rows are the vector sub_out_lines() counted, so the panel is
    // exactly as tall as what goes in it. A patch is coloured here too:
    // the edit tool usually arrives in a PILE with the calls around it,
    // which makes this — not the single-tool panel — the place its diff is
    // actually read.
    if (lines.empty()) {
        div(ctx, mk(panel.ent(), 1), ComponentConfig{}
            .with_label(tool_empty_note(m))
            .with_size(ComponentSize{percent(1.0f), pixels(code_line_pitch())})
            .with_transparent_bg().with_custom_text_color(theme::text_faint())
            .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f).with_debug_name("sub_out_empty"));
        return;
    }
    const bool isDiff = hanabi::diff::looks_like_diff(m.tool_result);
    for (size_t li = 0; li < lines.size(); ++li) {
        const std::string& line = lines[li];
        const hanabi::diff::LineKind kind =
            isDiff ? hanabi::diff::classify(line)
                   : hanabi::diff::LineKind::Context;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                .with_label(line.empty() ? " "
                                         : fmtutil::ellipsize(line, 90))
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(code_line_pitch())})
                .with_custom_text_color(
                    isDiff ? diff_line_fg(kind) : theme::text_faint())
                .with_font("mono", code_font_px())
                .with_line_height(pixels(code_line_pitch()))
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(diff_line_name(kind, li, "sub_out")));
        const std::optional<theme::Color> band = diff_line_bg(kind);
        if (band.has_value()) cfg.with_custom_background(*band);
        else cfg.with_transparent_bg();
        div(ctx, mk(panel.ent(), 1 + static_cast<int>(li)), cfg);
    }
}

void MainPaneSystem::render_notice_row(UIContext<InputAction>& ctx,Entity& parent,int index,const api::Message& m,float colW) {
    AppComponent* app=app_singleton(); const std::string key=notice_key(m,index);
    const bool open=app&&app->expandedNotices.count(key)!=0;
    const EventStyle st=event_style(m);
    // The notice is a band in its severity's tint, not a faint line
    // on the ground: 12% over the canvas, 8pt in from the sides, 5
    // above and below a 13pt line, with the chevron, the heading and
    // the sentence all in the severity ink. "Conversation lost" at
    // the weight of a timestamp is how the one warm object in the
    // transcript went missing.
    const theme::Color band =
        theme::over_opacity(st.tint, theme::canvas(), 0.12);
    const std::string heading =
        std::string(api::notice_kinds::title(
            api::notice_kinds::from_wire(m.subtitle))) + "   ";
    const std::string folded = api::notice_kinds::one_line(m.text);
    const float lineW =
        theme::text_px(heading, caption_px(), theme::type::EMPHASIS) +
        theme::text_px(folded, caption_px());
    // A chevron only where it leads somewhere. At a wide pane this
    // notice fits whole, and keeping the control pushed its words
    // 16pt right to offer the reader what they were already reading.
    // An open notice keeps it, so the way back doesn't vanish when a
    // resize makes the line fit.
    const bool chevron = open || api::notice_kinds::needs_disclosure(
                                     m.text, m.notice_info, lineW,
                                     colW - 16.0f);
    auto wrap=div(ctx,mk(parent,3600+index*10),ComponentConfig{}
        .with_size(ComponentSize{pixels(colW),children()})
        .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
        .with_margin(Margin{.bottom=pixels(6)})
        .with_custom_background(band).with_corner_radius(6.0f)
        .with_debug_name("notice_block"));
    auto head=div(ctx,mk(wrap.ent(),1),ComponentConfig{}
        .with_size(ComponentSize{pixels(colW),pixels(kNoticeH)})
        .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
        .with_align_items(AlignItems::Center)
        .with_padding(Padding{.top=pixels(5),.left=pixels(8),.right=pixels(8),.bottom=pixels(5)})
        .with_transparent_bg().with_custom_hover_bg(theme::hover_over(band))
        .with_corner_radius(6.0f)
        .with_cursor(chevron ? afterhours::ui::CursorType::Pointer
                             : afterhours::ui::CursorType::Default)
        .with_debug_name("event_row"));
    if (chevron) {
        head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&){});
        if(app&&head.ent().get<afterhours::ui::HasClickListener>().down){
            if(open)app->expandedNotices.erase(key);else app->expandedNotices.insert(key);
            invalidate_item_geometry(index);
        }
        div(ctx,mk(head.ent(),1),ComponentConfig{}
            .with_size(ComponentSize{pixels(10),pixels(13)}).with_margin(Margin{.right=pixels(6)})
            .with_transparent_bg()
            .with_on_draw_fg([open, ink = st.tint](RectangleType r){hanabi::glyph::chevron(r,!open,ink,3.0f);})
            .with_debug_name("notice_chev"));
    }
    div(ctx,mk(head.ent(),2),ComponentConfig{}
        .with_styled_label({{heading,st.tint,theme::type::EMPHASIS},
                            {folded,st.tint}})
        .with_size(ComponentSize{pixels(std::max(40.0f,colW-(chevron?32.0f:16.0f))),pixels(13)})
        .with_text_inset(0.0f,0.0f)
        .with_transparent_bg().with_font_size(caption_px()).with_alignment(TextAlignment::Left)
        .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f)
        .with_debug_name("notice_summary"));
    if(!open)return;
    auto body=div(ctx,mk(wrap.ent(),2),ComponentConfig{}
        .with_size(ComponentSize{pixels(colW-22.0f),children()})
        .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
        .with_margin(Margin{.left=pixels(22)}).with_transparent_bg().with_roundness(0.0f)
        .with_debug_name("notice_body"));
    render_rich_body(ctx,body.ent(),strip_inline_md(notice_full(m)),colW-22.0f);
    if(button(ctx,mk(body.ent(),9),ComponentConfig{}.with_label("Copy")
        .with_size(ComponentSize{pixels(52),pixels(22)}).with_custom_background(theme::row_card_fill())
        .with_corner_radius(6.0f).with_font_size(caption_px()).with_cursor(afterhours::ui::CursorType::Pointer)
        .with_debug_name("notice_copy"))){
        hanabi::clipboard::set_text(notice_full(m));
        hanabi::test_hooks::record_clipboard_text(notice_full(m));
    }
}

void MainPaneSystem::render_delivery_row(UIContext<InputAction>& ctx, Entity& parent,
                         int index, const api::Message& m,
                         AppComponent& app, float colW) {
    const std::string key = delivery_key(m, index);
    const bool open = delivery_is_open(app, key);
    const EventStyle st = event_style(m);

    auto wrap = div(ctx, mk(parent, 3700 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset), children()})
            .with_margin(Margin{.left = pixels(kEventInset)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("delivery_block"));

    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset),
                                     pixels(event_row_height())})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(0.3f)
            .with_debug_name("delivery_head"));
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (head.ent().get<afterhours::ui::HasClickListener>().down) {
        app.deliveryRows.record(key, !open);
        invalidate_item_geometry(index);
    }

    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(14), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([open](RectangleType r) {
                hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
            })
            .with_debug_name("delivery_chev"));

    (void)st;
    if (!m.wake_detail.empty()) hanabi::a11y::set_name(head.ent(), m.wake_detail);
    div(ctx, mk(head.ent(), 2),
        haloed(ComponentConfig{}
            .with_styled_label(
                {{fmtutil::ellipsize(delivery_head(m), 140), stamp_ink()}})
            .with_size(ComponentSize{pixels(colW - kEventInset - 14.0f),
                                     pixels(18)})
            .with_transparent_bg()
            .with_font_size(caption_px())
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("delivery_summary")));

    if (!open) return;

    auto body = div(ctx, mk(wrap.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{
                pixels(colW - kEventInset - kThinkingInset), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.left = pixels(kThinkingInset),
                                .bottom = pixels(kThinkingPadBot)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("delivery_body"));
    render_rich_body(ctx, body.ent(), strip_inline_md(m.text),
                     colW - kEventInset - kThinkingInset);
}

void MainPaneSystem::render_element_row(UIContext<InputAction>& ctx, Entity& parent,
                        int index, const api::Message& m, float colW) {
    // A card without a tree still reads as a card: its title, then
    // its words. The registry key, placement and revision are wire
    // facts for export, not something to print at the reader.
    std::string head_text = m.element().title;
    if (head_text.empty()) {
        head_text = m.element().element;
        if (const auto slash = head_text.rfind('/'); slash != std::string::npos)
            head_text = head_text.substr(slash + 1);
    }
    const std::string body_text = element_body(m);
    const float textW = element_text_w(colW);
    {
        element_ui::Host h = element_host(index);
        if (const auto plan = element_plan(m, h)) {
            static std::set<std::string> logged;
            const std::string line = api::elements::rung_log(*plan);
            if (logged.insert(h.session_id + m.element().instance +
                              std::to_string(m.element().revision)).second)
                std::fprintf(stderr, "%s\n", line.c_str());
            auto body = div(ctx, mk(parent, 3700 + index * 10),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(colW), children()})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_margin(Margin{.bottom = pixels(kThinkingPadBot)})
                    .with_transparent_bg().with_roundness(0.0f)
                    .with_debug_name("element_block"));
            body.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            body.ent().addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
            if (body.ent().has<afterhours::HasColor>())
                body.ent().get<afterhours::HasColor>().skip_hover_override = true;
            offer_message_menu(ctx, body.ent(), m);
            element_ui::card(h, m.element(), &ctx, *plan, colW,
                             &body.ent(), theme::panel_bg());
            return;
        }
    }

    auto wrap = div(ctx, mk(parent, 3700 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset), children()})
            .with_margin(Margin{.left = pixels(kEventInset)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("element_block"));
    wrap.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    wrap.ent().addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
    if (wrap.ent().has<afterhours::HasColor>())
        wrap.ent().get<afterhours::HasColor>().skip_hover_override = true;
    offer_message_menu(ctx, wrap.ent(), m);

    div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_label(fmtutil::ellipsize(head_text, 90))
            .with_custom_text_color(theme::text_secondary())
            .with_font_weight(theme::type::EMPHASIS)
            .with_size(ComponentSize{pixels(colW - kEventInset),
                                     pixels(event_row_height())})
            .with_transparent_bg()
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("element_head"));


    auto body = div(ctx, mk(wrap.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(textW), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kElementBodyGap),
                                .bottom = pixels(kThinkingPadBot),
                                .left = pixels(kThinkingInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("element_body"));
    // std/Chart with drawable data: the fence chart plotter draws it
    // (same marks, legend and a11y summary as a ```chart fence); the
    // text lines stay what search/copy/export read via the row text.
    if (const auto ce = element_chart_entry(m)) {
        render_chart_block(ctx, body.ent(), 5, ce, "chart", m.element().chart_source, textW);
        return;
    }
    // std/StatusDot (the reference): a drawn coloured dot beside its
    // label, not the word for the tone. Other native kinds draw their
    // parsed lines (element_kinds.h) as the body below.
    if (m.element().element == "std/StatusDot" && !m.element().native_tone.empty()) {
        const std::string tone = m.element().native_tone;
        const theme::Color dot = tone == "success" ? theme::status_review()
            : tone == "danger" ? theme::destructive()
            : tone == "warning" ? theme::status_idle()
            : tone == "info" ? theme::dot() : theme::text_faint();
        auto row = div(ctx, mk(body.ent(), 9),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(textW), pixels(line_pitch())})
                .with_flex_direction(FlexDirection::Row)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("element_statusdot"));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(14), pixels(line_pitch())})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([dot](RectangleType r) {
                    afterhours::draw_circle_v(afterhours::vec2{r.x + 5.0f, r.y + r.height * 0.5f}, 5.0f, dot);
                })
                .with_debug_name("element_statusdot_dot"));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(body_text)
                .with_size(ComponentSize{pixels(textW - 14.0f), pixels(line_pitch())})
                .with_transparent_bg().with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                .with_debug_name("element_statusdot_label"));
        return;
    }
    if (const std::string table = element_table_markdown(m); !table.empty()) {
        render_rich_body(ctx, body.ent(), table, textW);
        return;
    }
    render_ask_wrapped(ctx, body.ent(), 1, body_text,
                       ask_wrap_lines(body_text, textW), textW, line_pitch(),
                       theme::text_primary(), "element_line",
                       true, line_gap());
}

void MainPaneSystem::render_artifact_row(UIContext<InputAction>& ctx, Entity& parent,
                         int index, const api::Message& m,
                         AppComponent& app, float colW) {
    auto wrap = div(ctx, mk(parent, 3900 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW - kEventInset), children()})
            .with_margin(Margin{.left = pixels(kEventInset)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("artifact_block"));

    std::string detail = m.text;
    if (detail.empty() && !m.artifact().media_type.empty()) detail = m.artifact().media_type;
    const std::string& name = (m.subtitle == m.artifact().id && !m.artifact().file.empty())
                                  ? m.artifact().file
                                  : m.subtitle;
    const auto append = [&](const std::string& part) {
        if (part.empty()) return;
        if (!detail.empty()) detail += "  \xc2\xb7  ";
        detail += part;
    };
    if (m.artifact().file_count > 1)
        append(std::to_string(m.artifact().file_count) + " files, first shown");
    if (m.artifact().hidden) append("hidden");
    else switch (m.artifact().fetch) {
        case api::ArtifactFetch::Idle: break;  // a name to click, not a wait
        case api::ArtifactFetch::Pending: append("fetching\xe2\x80\xa6"); break;
        case api::ArtifactFetch::Unavailable:
            append("unavailable: " + m.artifact().unavailable_reason);
            break;
        case api::ArtifactFetch::Ready:
            if (m.artifact().is_image() && !m.image_path.empty() &&
                !hanabi::inline_image::available(m.image_path))
                append("unavailable: the image could not be decoded");
            break;
    }
    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_styled_label(
                {{std::string("artifact   "), theme::link()},
                 {fmtutil::ellipsize(name, 60), theme::text_primary()},
                 {detail.empty() ? std::string() : "   " + detail,
                  theme::text_faint()}})
            .with_size(ComponentSize{pixels(colW - kEventInset),
                                     pixels(kEventRowH)})
            .with_margin(Margin{.top = pixels(kEventRowGap),
                                .bottom = pixels(kEventRowGap)})
            .with_transparent_bg()
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("artifact_head"));
    // A plain click opens the artifact here, whatever it turns out to
    // be: a report to read, a notebook, a PDF with its exits. The bytes
    // aren't fetched until now (artifact_policy.h), so a first click
    // usually marks the row wanted and the preview opens when the read
    // lands, a frame or a network later. Cmd+click still opens the web
    // app's own page at this row's version (the reference's 0.8.9).
    if (Pane* owner = painting_pane(); owner != nullptr && owner->openSession &&
                                       !m.artifact().hidden) {
        const std::string sessionId = owner->openSession->summary.id;
        const std::string webUrl = model::artifact_web_url_for(
            app.webBaseUrl, sessionId, m.artifact().id, m.artifact().version);
        const std::string key = hanabi::artifact_policy::key_of(m.artifact());
        Entity& headEnt = head.ent();
        const auto open_now = [&]() {
            if (app.viewerImagePath.empty() && !app.companion.open) {
                app.viewerFocusBefore = hanabi::native_menu::viewer_focus_before(
                    static_cast<long long>(ctx.focus_id), static_cast<long long>(headEnt.id),
                    app.focusBeforeLastPress);
                app.viewerOpenerEntity = static_cast<long long>(headEnt.id);
            }
            app.artifactWanted.insert(key);
            // A report opens over the conversation and docks on request.
            // Docking it unasked would take 520pt from a window that may
            // only have 800 to give, and the reader asked to read it,
            // not to rearrange the room.
            static const std::string kDemoPosture = [] {
                const char* v = std::getenv("HANABI_COMPANION_POSTURE");
                return v != nullptr ? std::string(v) : std::string();
            }();
            companion_open::open(
                app, sessionId, companion_container::artifact_payload(m.artifact(), name),
                kDemoPosture.empty() ? companion_container::Posture::Overlay
                                     : companion_container::posture_of(kDemoPosture),
                companion_container::kDockedWidth);
        };
        headEnt.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        if (headEnt.has<afterhours::ui::HasCursor>())
            headEnt.get<afterhours::ui::HasCursor>().cursor =
                afterhours::ui::CursorType::Pointer;
        // HANABI_ARTIFACT_OPEN=<file>: the screenshot scenes open one
        // artifact without a hand. It goes through the click's own path,
        // fetch included, so a capture can't show a state a reader
        // couldn't reach.
        static const std::string kDemoOpen = [] {
            const char* v = std::getenv("HANABI_ARTIFACT_OPEN");
            return v != nullptr ? std::string(v) : std::string();
        }();
        static bool demoOpenSeeded = false;
        const bool demo = !demoOpenSeeded && !kDemoOpen.empty() &&
                          (kDemoOpen == m.artifact().file || kDemoOpen == name);
        if (demo) demoOpenSeeded = true;
        const bool pressed = headEnt.get<afterhours::ui::HasClickListener>().down || demo;
        if (pressed && hanabi::keys::cmd_or_ctrl_down() && !webUrl.empty() && !demo) {
            hanabi::links::open(webUrl);
        } else if (pressed) {
            open_now();
        }
    }

    if (m.artifact().hidden) return;
    // An audio clip plays from its row (iss-xxxx): Play / Pause, a bar
    // that fills as it plays, and the time. One clip at a time.
    if (artifact_playable(m)) {
        const std::string clip = m.artifact().local_path;
        const hanabi::audio::State st = hanabi::audio::state();
        const bool mine = st.path == clip;
        const bool playing = mine && st.playing;
        const double duration = mine && st.duration > 0 ? st.duration : 0.0;
        const double position = mine ? st.position : 0.0;
        auto row = div(ctx, mk(wrap.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(artifact_image_width(colW)),
                                         pixels(kArtifactAudioH)})
                .with_margin(Margin{.bottom = pixels(kArtifactImageGapBot),
                                    .left = pixels(kThinkingInset)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("artifact_audio"));
        if (button(ctx, mk(row.ent(), 1),
                   ComponentConfig{}
                       .with_label(playing ? "Pause" : "Play")
                       .with_size(ComponentSize{pixels(64), pixels(26)})
                       .with_custom_background(theme::panel_bg_2())
                       .with_border(theme::border_raised(), pixels(1.0f))
                       .with_corner_radius(6.0f)
                       .with_font_size(theme::type::SM)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_debug_name("artifact_audio_play"))) {
            if (playing) {
                hanabi::audio::pause();
            } else if (!hanabi::audio::play(clip)) {
                app.raise_toast("This clip could not be played.", std::string(),
                                AppComponent::ToastUndo::None);
            }
        }
        const float barW = std::max(40.0f, artifact_image_width(colW) - 64.0f - 120.0f);
        const float frac = duration > 0 ? static_cast<float>(std::min(1.0, position / duration))
                                        : 0.0f;
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(barW), pixels(kArtifactAudioH)})
                .with_margin(Margin{.left = pixels(10)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_bg([frac](RectangleType r) {
                    const float y = r.y + r.height * 0.5f - 2.0f;
                    afterhours::draw_rectangle(RectangleType{r.x, y, r.width, 4.0f},
                                               theme::border());
                    if (frac > 0.0f)
                        afterhours::draw_rectangle(
                            RectangleType{r.x, y, r.width * frac, 4.0f}, theme::accent());
                })
                .with_debug_name("artifact_audio_bar"));
        const double shownDuration =
            duration > 0 ? duration : hanabi::audio::known_duration(clip);
        div(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(hanabi::audio::clock(position) + " / " +
                            (shownDuration > 0 ? hanabi::audio::clock(shownDuration)
                                               : std::string("--:--")))
                .with_size(ComponentSize{pixels(100), pixels(kArtifactAudioH)})
                .with_margin(Margin{.left = pixels(10)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font("mono", theme::type::mono_points(12.0f))
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("artifact_audio_time"));
        return;
    }
    if (m.artifact().is_image() && !m.image_path.empty() &&
        hanabi::inline_image::available(m.image_path)) {
        const std::string ip = m.image_path;
        const float imgW = artifact_image_width(colW);
        const float imgH = hanabi::inline_image::fitted_height(
            ip, imgW, kArtifactImageMaxH);
        auto img = div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(imgW), pixels(imgH)})
                .with_margin(Margin{.top = pixels(kArtifactImageGapTop),
                                    .bottom = pixels(kArtifactImageGapBot),
                                    .left = pixels(kThinkingInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_on_draw_fg([ip, imgW, imgH](RectangleType r) {
                    hanabi::inline_image::draw(ip, r.x, r.y, imgW, imgH);
                })
                .with_debug_name("artifact_image"));
        img.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        static const bool kOpenDemo = [] {
            const char* v = std::getenv("HANABI_ARTIFACT_DEMO");
            return v != nullptr && std::string_view(v) == "open";
        }();
        static bool openDemoSeeded = false;
        const bool openNow = kOpenDemo && !openDemoSeeded;
        if (openNow) openDemoSeeded = true;
        if (img.ent().get<afterhours::ui::HasClickListener>().down || openNow) {
            if (app.viewerImagePath.empty()) {
                app.viewerFocusBefore = hanabi::native_menu::viewer_focus_before(
                    static_cast<long long>(ctx.focus_id), static_cast<long long>(img.ent().id),
                    app.focusBeforeLastPress);
                app.viewerOpenerEntity = static_cast<long long>(img.ent().id);
            }
            if (Pane* owner = painting_pane(); owner != nullptr && owner->openSession)
                companion_open::open(
                    app, owner->openSession->summary.id,
                    companion_container::artifact_payload(m.artifact(), name),
                    companion_container::Posture::Overlay,
                    companion_container::kDockedWidth);
        }
        return;
    }
}

void MainPaneSystem::render_compaction_divider(UIContext<InputAction>& ctx, Entity& parent,
                               int index, const api::Message& m,
                               AppComponent& app, float colW) {
    const std::string key = compaction_key(m, index);
    const bool hasSummary = !m.text.empty();
    // Screenshot affordance: HANABI_COMPACT_DEMO=open photographs the
    // fixture's marker with its summary shown, which a headless capture
    // has no click to reach. Once, for the first marker drawn; a real
    // run never sets it.
    static const bool kOpenDemo = [] {
        const char* v = std::getenv("HANABI_COMPACT_DEMO");
        return v != nullptr && std::string_view(v) == "open";
    }();
    static bool openDemoSeeded = false;
    if (kOpenDemo && hasSummary && !openDemoSeeded) {
        openDemoSeeded = true;
        app.expandedCompaction.insert(key);
        invalidate_item_geometry(index);
    }
    const bool open = hasSummary && app.expandedCompaction.count(key) != 0;

    auto wrap = div(ctx, mk(parent, 3700 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("compaction_block"));

    auto group = compaction_divider_row(
        ctx, wrap.ent(), 1, api::compaction::kCompleteLabel,
        theme::text_faint(), colW, hasSummary,
        [open](RectangleType r) {
            hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
        },
        "compaction_divider");
    if (hasSummary) {
        group.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        group.ent().addComponentIfMissing<afterhours::ui::HasCursor>(
            afterhours::ui::CursorType::Pointer);
        if (group.ent().get<afterhours::ui::HasClickListener>().down) {
            if (open) app.expandedCompaction.erase(key);
            else app.expandedCompaction.insert(key);
            invalidate_item_geometry(index);
            // The click has already moved the keyboard onto these words:
            // every HasClickListener takes focus on a mouse press
            // (afterhours_gaps.md #592). A disclosure is not a place to
            // type, so the caret goes back to the composer, the way the
            // find bar's close does.
            app.refocusComposer = true;
        }
    }
    if (!open) return;

    const float bodyW = compaction_summary_width(colW);
    const float bodyH = compaction_summary_height(m.text, colW) -
                        kCompactionSummaryPadBot;
    const auto lines = afterhours::ui::wrap_text(
        m.text, text_wrap_width(bodyW),
        afterhours::ui::UIComponent::DEFAULT_FONT, theme::type::XS);
    const auto summary_cfg = [&](const std::string& words, float h) {
        return hanabi::ui::built_config(ComponentConfig{}
            .with_label(words)
            .with_size(ComponentSize{pixels(bodyW), pixels(h)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::XS)
            .with_text_overflow(TextOverflow::Wrap)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("compaction_summary"));
    };
    if (!line_host_block(lines.size())) {
        div(ctx, mk(wrap.ent(), 2),
            summary_cfg(m.text, bodyH)
                .with_margin(Margin{.left = pixels(kCompactionSummaryInset),
                                    .bottom = pixels(kCompactionSummaryPadBot)}));
        return;
    }
    auto host = div(ctx, mk(wrap.ent(), 20),
                    spaced_host_cfg(bodyH, "compaction_summary")
                        .with_size(ComponentSize{pixels(bodyW), pixels(bodyH)})
                        .with_margin(Margin{.left = pixels(kCompactionSummaryInset),
                                            .bottom = pixels(kCompactionSummaryPadBot)}));
    const float pitch = lines.empty() ? bodyH
                                      : bodyH / static_cast<float>(lines.size());
    render_plain_lines(ctx, host.ent(), lines, [&](const std::string& ln) {
        return summary_cfg(ln, pitch);
    });
}

void MainPaneSystem::render_thinking_block(UIContext<InputAction>& ctx, Entity& parent,
                           int index, const api::Message& m,
                           AppComponent& app, float columnW) {
    // Thinking keeps to the work lane, as thinking_height measures it.
    const bool inRun = renderMessages_ && in_open_run(app, *renderMessages_, index);
    const float indent = inRun ? 20.0f : 0.0f;
    const float colW = work_lane(columnW) - indent;
    const std::string key = thinking_key(m, index);
    const bool open = thinking_is_open(app, key);
    const bool live = thinking_live(index);

    auto wrap = div(ctx, mk(parent, 3400 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), children()})
            .with_margin(Margin{.left=pixels(indent),.bottom=pixels(inRun?2.0f:kThinkingPadBot)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_bg([inRun](RectangleType r){
                if (inRun) afterhours::draw_rectangle({r.x-10.0f,r.y,2.0f,r.height+2.0f},
                    theme::wash(theme::roles().stamp, hanabi::transcript::kFoldRailOpacity));
            })
            .with_debug_name("thinking_block"));

    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), pixels(kThinkingRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top=pixels(4),.right=pixels(6),.bottom=pixels(4),.left=pixels(6)})
            .with_custom_background(theme::thinking_fill())
            .with_custom_hover_bg(theme::hover_over(theme::over_opacity(theme::roles().tab, theme::canvas(), 0.50)))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(6.0f)
            .with_debug_name("thinking_head"));
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (head.ent().get<afterhours::ui::HasClickListener>().down) {
        app.thinkingRows.record(key, !open);
        invalidate_item_geometry(index);
    }

    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(10), pixels(13)})
            .with_margin(Margin{.right=pixels(6)})
            .with_transparent_bg()
            .with_on_draw_fg([open, live](RectangleType r) {
                if (live) draw_streaming_dot(r);
                else hanabi::glyph::chevron(r, !open, stamp_ink(true), 3.0f);
            })
            .with_debug_name(live ? "thinking_streaming_dot" : "thinking_chev"));

    const float thinkingW =
        std::ceil(theme::text_px("Thinking", caption_px()));
    div(ctx, mk(head.ent(), 2), ComponentConfig{}
            .with_label("Thinking")
            .with_size(ComponentSize{pixels(thinkingW), pixels(13)})
            .with_margin(Margin{.right=pixels(6)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg().with_custom_text_color(stamp_ink())
            .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
            .with_roundness(0.0f).with_debug_name("thinking_summary"));
    // Elapsed, trailing, only while it streams. A settled row doesn't
    // price the reasoning in seconds.
    std::string elapsed;
    if (live && m.created_at > 0) {
        const std::int64_t ms = std::max<std::int64_t>(
            0, (capture_clock::now() - m.created_at) * 1000);
        elapsed = hanabi::thinking_elapsed::format(ms);
        if (elapsed.empty()) elapsed = "0s";
    }
    const float timerW = elapsed.empty()
                             ? 0.0f
                             : theme::text_px_mono(elapsed, theme::type::mono_points(10.0f)) + 6.0f;
    if (!open) {
        // The thought's tail: its last line, markers stripped, and
        // head-truncated to the room the row actually has. It used to
        // keep raw ** markers, cut by bytes -- straight through a
        // multi-byte character, sometimes -- and then ellipsize at the
        // end, which lost the newest words in exactly the narrow panes
        // where a tail matters.
        std::string text = m.text;
        while (!text.empty() &&
               (text.back() == '\n' || text.back() == ' ' || text.back() == '\t'))
            text.pop_back();
        const std::size_t nl = text.rfind('\n');
        if (nl != std::string::npos) text = text.substr(nl + 1);
        text = strip_inline_markers(strip_inline_md(text));
        // Exactly what the row lays out: 6 of padding either side, the
        // 10pt slot and its 6, the label as measured, and the 6 after
        // it. The old sum invented another 16, so the tail gave up
        // words the row had room for.
        const float used = 6.0f + 16.0f + thinkingW + 6.0f + 6.0f;
        const float budget = std::max(30.0f, colW - used - timerW);
        const std::string italic = hanabi::fonts::italic_face({});
        const std::string tail = hanabi::text::fit_tail_to_width(
            text, budget, [&italic](const char* t) {
                const float w = italic.empty()
                                    ? 0.0f
                                    : hanabi::fonts::measure_advance_in(
                                          italic.c_str(), t, caption_px());
                return w > 0.0f ? w : theme::text_px(t, caption_px());
            });
        auto tailCfg = hanabi::ui::built_config(ComponentConfig{}.with_label(tail)
            .with_size(ComponentSize{pixels(budget),pixels(13)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg().with_custom_text_color(stamp_ink())
            .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Clip).with_roundness(0.0f)
            .with_debug_name("thinking_tail"));
        if (!italic.empty()) tailCfg.with_font(italic, caption_px());
        div(ctx, mk(head.ent(), 3), tailCfg);
    }
    if (!elapsed.empty() && open)
        div(ctx, mk(head.ent(), 3), ComponentConfig{}
            .with_size(ComponentSize{pixels(std::max(0.0f, colW - timerW - 110.0f)), pixels(13)})
            .with_transparent_bg().with_debug_name("thinking_timer_spacer"));
    if (!elapsed.empty())
        div(ctx, mk(head.ent(), 4), ComponentConfig{}.with_label(elapsed)
            .with_size(ComponentSize{pixels(timerW), pixels(13)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg().with_custom_text_color(stamp_ink())
            .with_font("mono", theme::type::mono_points(10.0f)).with_alignment(TextAlignment::Right)
            .with_roundness(0.0f).with_debug_name("thinking_elapsed"));

    if (!open) return;

    auto body = div(ctx, mk(wrap.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{
                pixels(colW - 12.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top=pixels(4), .left = pixels(6)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("thinking_body"));
    const float bodyH = thinking_body_h(m.text, colW - 12.0f);
    const std::string italic = hanabi::fonts::italic_face({});
    const auto make = [&](const std::string& words, float h) {
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(words)
                       .with_size(ComponentSize{percent(1.0f), pixels(h)})
                       .with_line_height(pixels(thinking_line_h()))
                       .with_text_inset(0.0f, 0.0f)
                       .with_transparent_bg()
                       .with_custom_text_color(theme::text_secondary())
                       .with_font_size(thinking_body_px())
                       .with_text_overflow(TextOverflow::Wrap)
                       .with_alignment(TextAlignment::Left)
                       .with_roundness(0.0f)
                       .with_debug_name("thinking_text"));
        if (!italic.empty()) cfg.with_font(italic, thinking_body_px());
        return cfg;
    };
    const auto lines = thinking_lines(m.text, colW - 12.0f);
    if (lines.size() <= 32) {
        div(ctx, mk(body.ent(), 1), make(m.text, bodyH));
    } else {
        auto host = div(ctx, mk(body.ent(), 1),
                        spaced_host_cfg(bodyH, "thinking_text"));
        render_plain_lines(ctx, host.ent(), lines, [&](const std::string& ln) {
            return make(ln, thinking_line_h());
        });
    }
}

void MainPaneSystem::render_spawn_card(UIContext<InputAction>& ctx, Entity& parent,
                       int index, const api::Message& m, float paneWidth) {
    float rowW = paneWidth;
    // A fold-recognized spawn (EventKind::SubAgent) knows the child's
    // TITLE — the name it was actually given, and the only thing that
    // tells one of six concurrent children from another. The prompt is
    // the fallback for a spawn recognized only by its tool name, which
    // has no title to show.
    const std::string task = (m.kind == api::EventKind::SubAgent &&
                              !m.subtitle.empty())
                                 ? m.subtitle
                                 : tool_command(m);
    const bool failed = tool_failed(m);

    auto card = div(ctx, mk(parent, 240 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(rowW), pixels(kSpawnCardH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_margin(Margin{.bottom = pixels(kToolRowGap)})
            .with_padding(Padding{.top = pixels(0), .right = pixels(12),
                                  .bottom = pixels(0), .left = pixels(12)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("spawn_card"));

    // Sparkle icon (sub-agent). Uses the same sprite as the brand mark.
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(18), pixels(18)})
            .with_transparent_bg()
            .with_margin(Margin{.right = pixels(10)})
            .with_on_draw_fg([](RectangleType r) {
                if (!hanabi::icons::draw_at("brand", r.x + r.width * 0.5f,
                                            r.y + r.height * 0.5f, 14.0f,
                                            theme::accent())) {
                    // Drawn, not typed: the sparkle codepoint is in
                    // no loaded face and painted a replacement mark.
                    draw_asterisk(r, theme::accent());
                }
            })
            .with_debug_name("spawn_icon"));

    // Two-line-ish text column: label + task (stacked).
    auto textCol = div(ctx, mk(card.ent(), 2),
        ComponentConfig{}
            // Fill the remainder: content box = rowW - 24 (L/R pad); minus
            // icon(18) + icon margin(10) + status dot slot(16) = rowW - 68.
            // (Was rowW-180 for a 140px status slot that overflowed the card
            // by 12px every frame — the spawn_status NoWrap overflow spam.)
            .with_size(ComponentSize{pixels(rowW - 68.0f),
                                     pixels(kSpawnCardH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("spawn_textcol"));
    div(ctx, mk(textCol.ent(), 1),
        ComponentConfig{}
            .with_label("Spawned agent")
            .with_size(ComponentSize{percent(1.0f), pixels(16)})
            .with_transparent_bg()
            .with_custom_text_color(theme::accent())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("spawn_label"));
    div(ctx, mk(textCol.ent(), 2),
        ComponentConfig{}
            .with_label(fmtutil::ellipsize(task, 64))
            .with_size(ComponentSize{percent(1.0f), pixels(16)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("spawn_task"));

    // The outcome shape, not a coloured dot: a stopped child and a
    // finished one used to differ only in ink.
    const auto outcome = tool_outcome_of(m);
    (void)failed;
    div(ctx, mk(card.ent(), 3),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(16), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([outcome](RectangleType rr) {
                using O = hanabi::status_glyph::Outcome;
                if (outcome == O::Running) { draw_streaming_dot(rr); return; }
                hanabi::status_glyph::draw(
                    hanabi::status_glyph::for_outcome(outcome),
                    rr.x + rr.width - 6.0f, rr.y + rr.height * 0.5f, 10.0f,
                    outcome == O::Failed ? theme::danger()
                    : outcome == O::Completed ? theme::status_review()
                                               : theme::text_faint(),
                    theme::canvas());
            })
            .with_debug_name(std::string("spawn_status_") + hanabi::status_glyph::name_of(outcome)));
}

void MainPaneSystem::render_tool_block(UIContext<InputAction>& ctx, Entity& parent,
                       int index, const api::Message& m, float paneWidth) {
    float rowW = paneWidth;
    AppComponent* app = app_singleton();
    const std::string key = m.id.empty() ? "" : m.id;
    const bool expandable = tool_block_expandable(m);
    const bool open = expandable && app && tool_is_open(*app, key, m);
    // A single tool call is now clickable to reveal its captured output
    // (tool_result), exactly like a pile expands to its sub-rows. The
    // chevron shows only when there's something to expand.
    // Single tool row: prefix the node ("[cli:laptop] cmd") when known, same
    // as the pile header (the owner: "[cli:laptop] cd …"). Empty for local/unknown.
    const std::string oneCmd = tool_label(m);
    const bool narration = is_narration(m);
    Entity& head = tool_row(ctx, parent, 200 + index * 10, rowW,
                            /*expandable=*/expandable, open,
                            oneCmd, 1, narration ? std::string() : tool_caption(m),
                            tool_outcome_of(m) == hanabi::status_glyph::Outcome::Cancelled ? "cancelled" : "",
                            /*showCount=*/false,
                            api::tool_kinds::classify(m.subtitle), &m);
    head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
    offer_message_menu(ctx, head, m);
    if (expandable && app && !key.empty()) {
        if (head.get<afterhours::ui::HasClickListener>().down) {
            tool_toggle(*app, key, open, index);
        }
    }
    if (!open) div(ctx, mk(parent, 200+index*10+6), ComponentConfig{}
        .with_size(ComponentSize{pixels(rowW),pixels(kToolRowGap)}).with_transparent_bg()
        .with_debug_name("tool_item_gap"));
    if (open) {
        // Expanded output: a sunken monospace panel showing the first
        // kToolOutLines of the tool's captured result (a peek, not the full
        // log). The rows are tool_out_lines(m) — the same vector
        // tool_out_height() measured, so the panel cannot be the wrong
        // size for what goes in it.
        const std::vector<std::string> outLines =
            tool_out_lines(m, kToolOutLines);
        // An edit tool reports what it changed as a patch, and a patch
        // read in one flat grey is just text with punctuation. When the
        // output announces itself as a diff (a hunk header, or the
        // ---/+++ pair — never a leading "-" alone, which is also every
        // bullet list a tool ever printed), each row is coloured by what
        // it IS. See src/util/diff.h.
        const bool isDiff = hanabi::diff::looks_like_diff(m.tool_result);
        auto panel = div(ctx, mk(parent, 200 + index * 10 + 5),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW),
                                         pixels(tool_out_box_h(*app, m))})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::window_bg())
                .with_border(theme::border(), pixels(1.0f))
                .with_padding(Padding{.top = pixels(6), .right = pixels(10),
                                      .bottom = pixels(6),
                                      .left = pixels(12)})
                .with_margin(Margin{.top=pixels(5),.bottom = pixels(kToolRowGap)})
                .with_corner_radius(6.0f)
                .with_debug_name("tool_out"));
        // Render each line as its OWN fixed-pitch mono row — afterhours'
        // wrap treats '\n' as a word char (gap upstream a1b9a4b), so a single label
        // would run the whole log onto one wrapped blob. Per-line rows honor
        // the hard breaks and exactly match tool_out_height (lines*pitch).
        auto outCol = div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("tool_out_col"));
        if (outLines.empty())
            div(ctx, mk(outCol.ent(), 1), ComponentConfig{}
                .with_label(tool_empty_note(m))
                .with_size(ComponentSize{percent(1.0f), pixels(code_line_pitch())})
                .with_transparent_bg().with_custom_text_color(theme::text_faint())
                .with_font_size(caption_px()).with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f).with_debug_name("tool_out_empty"));
        for (size_t li = 0; li < outLines.size(); ++li) {
            const std::string& ln = outLines[li];
            const hanabi::diff::LineKind kind =
                isDiff ? hanabi::diff::classify(ln)
                       : hanabi::diff::LineKind::Context;
            auto cfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(ln.empty() ? " " : ln)
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(code_line_pitch())})
                    .with_custom_text_color(diff_line_fg(kind))
                    .with_font("mono", code_font_px())
                    .with_line_height(pixels(code_line_pitch()))
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    // Named by what the line IS, so a scripted test can
                    // address "the second added line" — the classification
                    // is not otherwise observable from outside (the
                    // harness can assert geometry and text, never colour).
                    .with_debug_name(diff_line_name(kind, li)));
            // A wash behind the whole row, not just the glyphs: a changed
            // line should be findable by scanning the block, which is what
            // a coloured band does and a coloured word does not.
            const std::optional<theme::Color> band = diff_line_bg(kind);
            if (band.has_value()) cfg.with_custom_background(*band);
            else cfg.with_transparent_bg();
            div(ctx, mk(outCol.ent(), 1 + static_cast<int>(li)), cfg);
        }
    }
}

}  // namespace ecs
