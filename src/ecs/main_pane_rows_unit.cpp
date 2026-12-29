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
        // A restored tab on a launch whose catalog never landed isn't a
        // conversation that failed on its own. It gets the same
        // recovery card Home draws, because this pane is where the
        // reader actually is, and a transcript retry against a refused
        // backend could only repeat its sentence. A thread that fails
        // behind a catalog that did land keeps its own note.
        if (app.catalog_size() == 0 && !app.liveListSeen &&
            app.listState == LoadState::Error) {
            auto scroll = div(ctx, mk(parent, 81),
                preset::ScrollPanel()
                    .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
                    .with_custom_background(theme::chrome::content())
                    .with_padding(Padding{.top = pixels(16), .right = pixels(24),
                                          .bottom = pixels(16), .left = pixels(24)})
                    .with_debug_name("startup_recovery_scroll"));
            hanabi::apply_scroll_prefs(scroll.ent());
            list_failure_card(ctx, scroll.ent(), app, paneW - 48.0f);
            return;
        }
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
    lf.broadcast_mode = hanabi::redact::broadcast_mode();
    lf.tool_fold_mode = hanabi::fold::to_int(fold_mode());
    const hanabi::transcript_display::Tools toolMode =
        hanabi::transcript_display::tools_from(
            Settings::get().get_tool_calls_in_chat());
    lf.tool_calls = static_cast<int>(toolMode);
    lf.fold_background_updates = Settings::get().get_fold_background_updates();
    lf.response_streaming = static_cast<int>(
        hanabi::transcript_display::streaming_from(
            Settings::get().get_response_streaming()));
    lf.render_math = Settings::get().get_render_math();
    // A quieter mode has already decided which rows stand, so folding the
    // survivors into a stretch as well could put a running call -- or the
    // header it earned -- behind a second disclosure nobody asked for.
    lf.compress_runs = Settings::get().get_compress_runs() &&
                       toolMode == hanabi::transcript_display::Tools::ShowAll;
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
    // What a row is to the display mode (ui/transcript_display.h). Safety
    // gathers every row no mode may hide into one answer here, because a
    // failed call beside successful ones and an alert nobody classified
    // are how a quiet mode quietly loses the thing that mattered.
    const auto display_row = [&](const api::Message& m) {
        namespace td = hanabi::transcript_display;
        if (m.kind == api::EventKind::Ask) return td::Row::Safety;
        if (m.role == api::Role::Tool && tool_failed(m)) return td::Row::Safety;
        if (m.kind == api::EventKind::Notice &&
            api::notice_kinds::severity(
                api::notice_kinds::from_wire(m.subtitle)) ==
                api::notice_kinds::Severity::Alert)
            return td::Row::Safety;
        if (m.kind == api::EventKind::RunOutcome)
            return m.run_outcome == "completed" || m.run_outcome.empty()
                       ? td::Row::Quiet
                       : td::Row::Safety;
        if (is_delivery(m))
            return m.tool_status == "failed" || m.tool_status == "error"
                       ? td::Row::Safety
                       : td::Row::Delivery;
        if (is_artifact(m) || is_element(m)) return td::Row::Content;
        if (is_spawn_tool(m) || m.role == api::Role::Tool) return td::Row::Tool;
        if (is_thinking(m)) return td::Row::Thinking;
        if (is_one_line_event(m) || is_compaction(m)) return td::Row::Quiet;
        return td::Row::Speech;
    };
    const auto display_hides = [&](int k) {
        namespace td = hanabi::transcript_display;
        const auto& m = msgs[k];
        const td::Row row = display_row(m);
        if (td::hides(toolMode, row, m.tool_status == "completed")) return true;
        if (row != td::Row::Delivery || !lf.fold_background_updates) return false;
        // Replaced means a newer assistant reply in this same turn. The
        // walk stops at the reader's next message, so it costs a turn at
        // most, and only for a delivery row being classified.
        bool replaced = false;
        for (int j = k + 1; j < n; ++j) {
            if (msgs[j].role == api::Role::User) break;
            if (msgs[j].role == api::Role::Assistant &&
                msgs[j].kind == api::EventKind::Text && !msgs[j].text.empty()) {
                replaced = true;
                break;
            }
        }
        return td::folds_background(true, m.text.size(), replaced);
    };
    const auto pile_member = [&](int k) {
        // A failed call never joins a pile, in any mode: collapsed behind
        // a "3 steps" header is hidden, whatever the mode calls itself.
        return msgs[k].role == api::Role::Tool && !is_spawn_tool(msgs[k]) &&
               !tool_failed(msgs[k]) && !display_hides(k);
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
        // A hidden row ends the block rather than being spanned by it.
        // An error stays in its run, because the header's clock and counts
        // are the run's; the block simply won't fold over it, below.
        if (display_hides(k)) return K::Boundary;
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
        for (std::size_t j = b.lo; j < b.hi; ++j)
            if (tool_failed(msgs[static_cast<int>(j)])) return false;
        lo = static_cast<int>(b.lo);
        hi = static_cast<int>(b.hi);
        return true;
    };
    // A stretch holding a failed call doesn't fold, in any mode: its
    // header stands open over the rows, the way a stretch the reader
    // opened does. Collapsed behind "4 steps" is hidden, whatever the
    // header admits to in passing.
    const auto stretch_holds_error = [&](const hanabi::stretch::Block& b) {
        for (std::size_t j = b.lo; j < b.hi; ++j)
            if (tool_failed(msgs[static_cast<int>(j)])) return true;
        return false;
    };
    const auto stretch_forced_open = [&](int k) {
        if (!lf.compress_runs || k < 0 || k >= n ||
            !hanabi::stretch::routine(stretch_kind(k)) ||
            (k > 0 && hanabi::stretch::routine(stretch_kind(k - 1))))
            return false;
        const hanabi::stretch::Block b = hanabi::stretch::block_at(
            static_cast<std::size_t>(k), static_cast<std::size_t>(n),
            [&](std::size_t j) { return stretch_kind(static_cast<int>(j)); });
        return hanabi::stretch::folds(b, static_cast<std::size_t>(n),
                                      threadLive) &&
               stretch_holds_error(b);
    };
    const auto classify = [&](std::size_t idx) -> model::RowClass {
        const int i = static_cast<int>(idx);
        const auto& m = msgs[i];
        model::RowClass c;
        if (lf.show_date_dividers && i > 0 && starts_new_day(msgs[i - 1], m))
            c.before += kDateDividerH;
        if (i == firstUnread) c.before += kNewDividerH;
        if (display_hides(i)) {
            c.kind = is_thinking(m) ? model::RowGeom::Thinking
                     : is_delivery(m) ? model::RowGeom::Delivery
                     : m.role == api::Role::Tool || is_spawn_tool(m)
                         ? model::RowGeom::ToolBlock
                         : model::RowGeom::Event;
            c.hidden = true;
            c.before = 0.0f;
            return c;
        }
        int lo = 0, hi = 0;
        if (stretch_bounds(i, lo, hi)) {
            c.kind = model::RowGeom::Stretch;
            c.span = static_cast<std::uint32_t>(hi - lo);
            c.hidden = i != lo;
            return c;
        }
        if (lf.compress_runs &&
            (app.expandedStretches.count(id_of(idx)) != 0 ||
             stretch_forced_open(i)))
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
        // An outcome riding under a bubble follows the same mode as one
        // standing as its own row: Zen drops a completed run's divider
        // and keeps a run that ended badly.
        if (draws_outcome(m, i == n - 1) &&
            !hanabi::transcript_display::hides(
                toolMode, m.run_outcome == "completed" || m.run_outcome.empty()
                              ? hanabi::transcript_display::Row::Quiet
                              : hanabi::transcript_display::Row::Safety))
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

    // Previous Turn and Next Turn, over the reader's own prompts in the
    // focused pane. The prompt list is built on the press, not kept: a
    // chord is rare, and a memo would have to answer for every mutation.
    if (app.requestTurnStep != 0 && pane_index(app, pane) == app.focusedPane && n > 0) {
        const int delta = app.requestTurnStep;
        app.requestTurnStep = 0;
        std::vector<std::size_t> prompts;
        for (int i = 0; i < n; ++i)
            if (msgs[i].role == api::Role::User &&
                msgs[i].kind == api::EventKind::Text)
                prompts.push_back(static_cast<std::size_t>(i));
        const auto here = led.anchor_at(curOffset - ledgerOriginY);
        if (const auto target = hanabi::transcript_display::turn_target(
                prompts, here.row, here.offset, delta)) {
            anchor.id = id_of(*target);
            anchor.row = *target;
            anchor.offset = 0.0f;
            anchor.bottom = false;
            s_scrollOverride = true;
            s_follow = false;
        }
    }

    // Opening at your last message. The first-open request is the same one
    // that pins the bottom; this answers it with the reader's newest
    // prompt instead, when the thread has one. A tab switch doesn't set
    // the request, so a parked place still wins there.
    if (wantOpenBottom && Settings::get().get_open_at_last_message() &&
        !s_scrollOverride && n > 0) {
        for (int i = n - 1; i >= 0; --i) {
            if (msgs[i].role != api::Role::User ||
                msgs[i].kind != api::EventKind::Text)
                continue;
            anchor.id = id_of(static_cast<std::size_t>(i));
            anchor.row = static_cast<std::size_t>(i);
            anchor.offset = 0.0f;
            anchor.bottom = false;
            s_scrollOverride = true;
            s_follow = false;
            break;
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
                (app.expandedStretches.count(id_of(static_cast<std::size_t>(i))) != 0 ||
                 stretch_forced_open(i)))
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
        const int64_t newestSeq = newest_seq_for(*pane.openSession, pane.transcriptMutation.revision);
        if (newestSeq > 0 && newestSeq > Settings::get().get_read_seq(openId0)) {
            Settings::get().set_read_seq(openId0, newestSeq);
            mark.unreadSeq = newestSeq;
        }
    }
    if (const int64_t readSeq = Settings::get().get_read_seq(openId0); readSeq > 0) {
        const api::SessionSummary* sum = app.find_summary(openId0);
        auto mirrored = app.readMirrored.find(openId0);
        const int64_t last = mirrored == app.readMirrored.end() ? 0 : mirrored->second;
        if (atBottom && last < readSeq && std::getenv("HANABI_DUMP"))
            std::fprintf(stderr,
                         "read mirror: %s readSeq=%lld newestSeq=%lld lastSeq=%lld sum=%d inbox=%d "
                         "pending=%s\n",
                         openId0.c_str(), static_cast<long long>(readSeq),
                         static_cast<long long>(newest_seq_for(*pane.openSession, pane.transcriptMutation.revision)),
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


}  // namespace ecs
