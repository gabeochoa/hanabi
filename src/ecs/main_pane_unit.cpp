// MainPaneSystem's frame, the digest views and the shell it lays panes
// out in, plus the factories main.cpp registers.
//
// The rest of the system is in the main_pane_*_unit.cpp files beside this
// one. It used to be a single unit because the whole class was defined in
// its header, and at 23,600 lines that unit was the clean build's critical
// path by a factor of two and the slowest possible price for any edit
// inside it. The declarations and small helpers stayed in the header; the
// large render methods moved out, grouped by what they draw.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"

#include "bidi_preview.h"
#include "main_pane_system.h"
#include "sidebar_buckets.h"
#include "../plugins/native_plugins.h"
#include "../ui/title_emoji.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_main_pane_system() {
    return std::make_unique<MainPaneSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_send_routing_system() {
    return std::make_unique<SendRoutingSystem>();
}

void MainPaneSystem::for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) {
    hanabi::prof::Scope _sys("system.main_pane");
    hanabi::audio::advance(dt);
    {
        // Faces faces' clock and motion gates (ui/status_mark.h).
        auto& mo = hanabi::status_mark::faces_motion();
        hanabi::status_mark::faces_advance(dt);
#if defined(AFTER_HOURS_ENABLE_E2E_TESTING)
        constexpr bool scripted = true;
#else
        const bool scripted = hanabi::links::headless();
#endif
        mo.reduceMotion = !scripted && hanabi::os_reduce_motion();
        mo.appActive = std::getenv("HANABI_TEST_APP_INACTIVE") == nullptr &&
                       (scripted || hanabi::os_app_active());
        mo.windowVisible = std::getenv("HANABI_TEST_APP_HIDDEN") == nullptr &&
                           (scripted || hanabi::os_window_visible());
    }
    auto* layout = find_singleton<LayoutComponent>();
    auto* app = find_singleton<AppComponent>();
    if (!layout || !app) return;
    // The shell records this frame's Browser hosts as it draws them, and a
    // digest view records none -- which is how the mount pass knows every
    // open page belongs at zero size rather than in a rect from last frame.
    app->webHosts.clear();
    hanabi::chat_widgets::frame_mounts().clear();
    app->webMountStates.clear();
    app->gridMenuOpen = false;  // the tab bar says so again if it draws one
    if (!app->backendSettings.web_panels.empty())
        for (const auto& mounted : hanabi::plugins::native::mounted())
            if (mounted.web_panel)
                app->webMountStates[mounted.key] = {mounted.url, mounted.error,
                                                    mounted.can_back,
                                                    mounted.can_forward};
    if (!markdown_host::host().ready()) {
        markdown_host::host().height = [](const std::string& text, float w) {
            return rich_body_h(text, w);
        };
        markdown_host::host().draw = [this](UIContext<InputAction>& c, Entity& parent,
                                            const std::string& text, float w, float winTop,
                                            float winBot, float bodyTop,
                                            const std::string& find) {
            render_rich_body(c, parent, text, w, winTop, winBot, bodyTop, find, -1);
        };
    }
    // A link card landed or changed: the rows under it re-measure.
    if (app->linkPreviews.revision != linkRevisionSeen_) {
        linkRevisionSeen_ = app->linkPreviews.revision;
        model::transcript_ledgers().mark_all_dirty();
    }
    app->focusBeforeLastPress = app->focusAtFrameStart;
    app->focusAtFrameStart = static_cast<long long>(ctx.focus_id);
    for (Pane& p : app->panes) hanabi::tab_find::sync_pane(app->findStates, p, p.selectedId);
    const double zoomSignature =
        text_zoom() + side_zoom(true) * 1000.0 + side_zoom(false) * 1000000.0;
    // A diff setting changes how tall a card is, so the ledgers re-measure
    // the way they do for a zoom. Colours ride along; dirtying for a colour
    // costs one re-measure and keeps this to one signature.
    const std::string diffSettings = Settings::get().get_diff_layout() + "/" +
                                     Settings::get().get_diff_colors() +
                                     (Settings::get().get_diff_hide_whitespace() ? "/hide" : "") +
                                     (Settings::get().get_diff_cards() ? "/cards" : "");
    if (diffSettings != lastDiffSettings_) {
        const bool first = lastDiffSettings_.empty();
        lastDiffSettings_ = diffSettings;
        if (!first) invalidate_body_geometry();
    }
    if (zoomSignature != lastTextZoom_ || Settings::get().get_line_spacing() != lastLineSpacing_) {
        lastTextZoom_ = zoomSignature;
        lastLineSpacing_ = Settings::get().get_line_spacing();
        model::transcript_ledgers().mark_all_dirty();
        afterhours::ui::detail::wrap_memo::clear();
    }

    Entity& uiRoot = ui_imm::getUIRootEntity();
    const auto& r = layout->main;
    const bool chat = app->view == SmartView::Chat;
    const bool splitView = chat && app->groupCount > 1;
    const float contentH = r.height;
    // The tree's frame for this frame: every card, cell, stage and
    // gutter in window coordinates. The tab bar rebuilds the same
    // frame from the same inputs, so strips and bodies cannot disagree.
    if (const auto* window = app->layoutDocument.live_window()) {
        const auto& ws = layout->workspace;
        shellFrame_ = model::shell_frame(
            app->layoutDocument, *window,
            model::LayoutRect{ws.x, ws.y, ws.width, ws.height},
            layout->tabStripHeight, 36.0, model::effective_pane_zoom(*app));
    } else {
        shellFrame_ = {};
    }
    auto panelCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(r.width), pixels(contentH)})
            .with_absolute_position()
            .with_translate(r.x, r.y)
            .with_transparent_bg()
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_roundness(0.0f)
            .with_render_layer(1)
            .with_debug_name("main_pane"));
    auto panel = div(ctx, mk(uiRoot, 2000), panelCfg);

    // The composer ALWAYS renders (the owner: "it should just always render …
    // why would we hide it at any point"). It renders as its OWN absolute
    // strip at layout->composer — the SAME dedicated-rect pattern the
    // status bar uses to sit reliably at the bottom every frame — NOT as a
    // flex sibling of the content (which a tall transcript could overflow
    // and push off-screen). LayoutSystem carves layout->composer out of the
    // bottom of layout->main, so content + composer never overlap. It
    // replies to the open thread when one is open, else kicks off a NEW
    // conversation. It ALWAYS renders (even on a backend that can't send —
    // it shows a disabled input with a reason, so it never silently
    // vanishes: the whole 'no chat input' saga was a send-capability check
    // hiding it entirely).
    // Reserve the composer strip UNCONDITIONALLY so the input is always on
    // screen (render_composer disables it + shows a reason when the backend
    // can't send).
    if (app->escape == EscapeIntent::CloseFind) {
        Pane* found = &app->pane();
        if (!found->findOpen)
            for (Pane& candidate : app->panes)
                if (candidate.findOpen) {
                    found = &candidate;
                    break;
                }
        Pane& target = *found;
        target.findOpen = false;
        target.findIndex = 0;
        target.findCurrent = {};
        app->refocusComposer = true;
    }
    // Newest-first turns the chord round with the start: Cmd+G walks
    // AWAY from where the search began, toward older matches; the
    // chevrons keep their fixed meaning (up older, down newer).
    const bool chordOlder = Settings::get().get_find_newest_first();
    if (app->pane().findOpen && app->requestFindStep != 0) {
        const hanabi::find_nav::Step step =
            (app->requestFindStep < 0) != chordOlder
                ? hanabi::find_nav::Step::Prev
                : hanabi::find_nav::Step::Next;
        const int count = std::abs(app->requestFindStep);
        app->requestFindStep = 0;
        for (int i = 0; i < count; ++i)
            apply_find_step(app->pane(), step);
    }
    // Test-only (HANABI_FIND_STEP=<±n>): the harness cannot press a Cmd
    // chord (afterhours_gaps.md #49), so this feeds the same step the
    // chord feeds, |n| times, on the first frame that has a tally to move
    // over. Everything below the two key reads is then under test.
    if (app->pane().findOpen && !findStepApplied_) {
        const int n = hanabi::test_hooks::find_step();
        if (n != 0 && app->pane().findCount > 0) {
            const hanabi::find_nav::Step s =
                (n < 0) != chordOlder ? hanabi::find_nav::Step::Prev
                                      : hanabi::find_nav::Step::Next;
            for (int i = 0; i < (n < 0 ? -n : n); ++i)
                apply_find_step(app->pane(), s);
            findStepApplied_ = true;
        }
    }
    if (app->escape == EscapeIntent::ClearTranscript) {
        // Step one of the composer's two-step Escape is "dismiss the
        // transient thing", and a live selection is a transient thing. The
        // composer has to know this press was spent, so record it before
        // the selection is dropped rather than asking afterwards.
        app->escapeDismissedTransient =
            hanabi::text_select::state().has_range();
        hanabi::text_select::clear();
    } else {
        app->escapeDismissedTransient = false;
    }

    // 98 is the one-row strip. A draft that has grown past one row makes
    // the whole strip taller, so the transcript above it gets shorter
    // rather than being painted over -- the bar renders on layer 2 and
    // would happily cover the last lines of the conversation otherwise.
    if (app->lastComposerPaneW <= 0.0f)
        app->lastComposerPaneW = layout->composer.width > 0.0f
                                     ? layout->composer.width
                                     : layout->main.width;
    app->lastPaneContentH = layout->main.height + layout->composer.height;
    // The composer row is one height for both split panes: the taller of
    // the two attachment strips, so neither pane's chips are clipped.
    const int paneCount = static_cast<int>(app->active_pane_count());
    grow_composer_memory(app->panes.size());
    const int settingsPane = [&]() -> int {
        if (app->view != SmartView::Chat) return -1;
        for (int i = 0; i < paneCount && i < static_cast<int>(app->panes.size()); ++i)
            if (model::is_settings_tab(app->panes[static_cast<std::size_t>(i)].selectedId))
                return i;
        return -1;
    }();
    const bool settingsTab = settingsPane >= 0 && app->groupCount <= 1;
    const bool reservedTab = app->groupCount <= 1 && app->view == SmartView::Chat &&
                             model::is_reserved_tab(app->pane().selectedId) &&
                             !model::is_new_panel(app->pane().selectedId);
    app->showSettings = settingsPane >= 0;
    if (settingsPane < 0) app->settingsHostW = 0.0f;
    // One dock height per pane. Panes in a column don't share a floor,
    // so a tall draft in one must not shorten the transcript in another.
    composerHeights_.assign(static_cast<std::size_t>(std::max(paneCount, 1)), 0.0f);
    for (int i = 0; i < paneCount; ++i) {
        const std::string& id = app->panes[static_cast<std::size_t>(app->clamp_pane(i))].selectedId;
        if (chat && ((model::is_reserved_tab(id) && !model::is_new_panel(id)) || model::is_empty_cell(id))) continue;
        float leafW = layout->composer.width;
        float leafContentH = app->lastPaneContentH;
        bool leafMini = false;
        for (const model::ShellLeaf& leaf : shellFrame_.leaves)
            if (leaf.pane == i && !leaf.group_selected) {
                leafW = static_cast<float>(leaf.rect.width);
                leafMini = leaf.mini;
                leafContentH = static_cast<float>(leaf.rect.height) -
                               (leaf.mini ? shell::strip_height(true)
                                          : layout->tabStripHeight);
            }
        // This pane's text, at this pane's factor and in this pane's
        // composer size. The queue and the question dock are measured
        // here and drawn in render_composer, so both have to open the
        // same scopes or a mini's dock is priced full size.
        const PaneTextScope paneText(pane_factor(leafMini));
        const bool capsule =
            chat && app->composer_target_for(i).session_id.empty();
        if (capsule) leafW = new_chat_form(leafW, leafContentH, 144.0f).w;
        const ComposerTypeScope composerType(
            app->composer_target_for(i).session_id.empty(), capsule);
        const float own = composer_base_h() + dockExtra_[static_cast<std::size_t>(i)] +
                          attachments_h(*app, app->composer_target_for(i), leafW) +
                          composer_extra_h(composerRows_[static_cast<std::size_t>(i)]) +
                          queue_h(*app, i);
        float askH = 0.0f;
        if (chat) {
            const AskPaneScope askScope(
                app->panes[static_cast<std::size_t>(app->clamp_pane(i))],
                leafW, leafContentH, own,
                i == app->clamp_pane(app->focusedPane));
            askH = ask_card_h(*app);
        }
        composerHeights_[static_cast<std::size_t>(i)] = own + askH;
    }
    const int focused = app->clamp_pane(app->focusedPane);
    // A focused surface or empty cell has no composer to retire the
    // keyboard flags, so this frame does it here.
    if (chat && (focused >= paneCount ||
                 composerHeights_[static_cast<std::size_t>(focused)] <= 0.0f)) {
        app->askOnScreen = false;
        app->askFocused = false;
    }
    {
        bool focusedMini = false;
        for (const model::ShellLeaf& leaf : shellFrame_.leaves)
            if (leaf.pane == focused && !leaf.group_selected) focusedMini = leaf.mini;
        const PaneTextScope paneText(pane_factor(focusedMini));
        const ComposerTypeScope composerType(
            app->composer_target_for(focused).session_id.empty(),
            chat && app->composer_target_for(focused).session_id.empty());
        app->lastComposerChromeH =
            composer_base_h() + dockExtra_[static_cast<std::size_t>(focused)] +
            attachments_h(*app) +
            composer_extra_h(composerRows_[static_cast<std::size_t>(focused)]);
    }
    layout->composerHeight = reservedTab ? 0.0f
                                         : composerHeights_.empty()
                                               ? kComposerBaseH
                                               : composerHeights_[static_cast<std::size_t>(std::min(focused, paneCount - 1))];
    if (!chat)
        layout->composerHeight = kComposerBaseH +
                                 dockExtra_[static_cast<std::size_t>(focused)] +
                                 attachments_h(*app);
    const bool composerKickoff =
        !(app->view == SmartView::Chat && app->pane().openSession) &&
        !model::is_surface_tab(app->pane().selectedId);

    // Content fills the pane (layout->main already excludes the composer).
    auto content = div(ctx, mk(panel.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("main_content"));

    // ---- The list's keyboard cursor -----------------------------------
    // Moved over the rows the PREVIOUS frame drew. That order is the one
    // the reader is looking at — sections, folds and caps already applied
    // — so it cannot disagree with the screen the way a second copy of the
    // ordering rules eventually would.
    listRowsPrev_ = listRows_;
    listRows_.clear();
    listCursorY_ = -1.0f;
    listCursorH_ = 0.0f;
    listY_ = kListTopPad;
    if (move_list_cursor(*app)) {
        // The list has the keyboard now. afterhours keeps the last
        // clicked widget focused, and a focused button answers Enter —
        // so without this, Enter on a list row also re-fires whatever
        // was clicked to get here (the smart view in the sidebar, which
        // promptly switched back to the list).
        ctx.set_focus(ctx.ROOT);
    }
    // Enter opens the row the cursor is on. It cannot collide with the
    // composer's Enter: that one is the text field's own on_submit and
    // only fires while the field has focus, which is exactly when the
    // arrows were never ours either.
    if (!app->listCursorId.empty() && app->view != SmartView::Chat &&
        !any_text_field_focused() &&
        app->activate == ActivateIntent::ListCursor)
        app->requestOpenTab = app->listCursorId;

    if (!chat) {
        const auto& ws = layout->workspace;
        shell_card(ctx, uiRoot, 2100,
                   RectangleType{ws.x, ws.y, ws.width, ws.height},
                   layout->tabStripHeight, false, false);
    }
    switch (app->view) {
        case SmartView::Chat: {
            hanabi::prof::Scope _pshell("main_pane.shell");
            render_shell(ctx, uiRoot, *app, settingsPane);
            break;
        }
        case SmartView::Home:
            render_home(ctx, content.ent(), *app, r.width, contentH);
            break;
        case SmartView::Blocked:
            render_digest(ctx, content.ent(), *app, "Blocked on you",
                          r.width, contentH, ecs::model::in_blocked_view<api::SessionSummary>,
                          "Nothing is waiting on you",
                          "Threads that need a decision, an approval, or an "
                          "answer will collect here instead of hiding in Home.");
            break;
        case SmartView::Review:
            render_digest(ctx, content.ent(), *app, "Ready for review",
                          r.width, contentH, ecs::model::in_review_view<api::SessionSummary>,
                          "Nothing to review yet",
                          "Finished work that wants your eyes before it lands "
                          "will appear here when a lane hands it back.");
            break;
        case SmartView::Starred:
            // Where the pins live, when that is not simply "synced"
            // (api/pins_wire.h; the reference's Pinned sync note).
            digestNote_ = app->pinSync.note().value_or(std::string());
            render_digest(ctx, content.ent(), *app, "Pinned", r.width,
                          contentH, ecs::model::in_starred_view<api::SessionSummary>,
                          "No pinned conversations",
                          "Pin a thread from its tab or its right-click menu "
                          "and it will stay within reach here.");
            digestNote_.clear();
            break;
        case SmartView::Archived:
            render_digest(ctx, content.ent(), *app, "Archived", r.width,
                          contentH, ecs::model::in_archived_view<api::SessionSummary>,
                          "Nothing archived",
                          "Archived threads rest here, out of Home. Sending a "
                          "message to one brings it back.",
                          true);
            break;
    }

    // The ONE composer, rendered as its own absolute strip at
    // layout->composer (the SAME pattern the status bar uses to pin
    // reliably to the bottom). It is a direct uiRoot child; afterhours
    // absolute+translate is SCREEN-space (a uiRoot child's final pos ==
    // its translate), so pass the composer rect's screen top-left. No view
    // can hide it and no transcript overflow can push it off-screen.
    // ALWAYS rendered — render_composer disables the input + shows a reason
    // when the backend can't send, rather than the pane hiding it.
    {
        hanabi::prof::Scope _pcomposer("main_pane.composer");
        const auto& cr = layout->composer;
        model::CaretYield::ReconcileInputs yieldIn;
        yieldIn.splitView = splitView;
        yieldIn.settingsPane = settingsPane;
        yieldIn.settingsTab = settingsTab;
        yieldIn.focusedPane = app->clamp_pane(app->focusedPane);
        yieldIn.focusIdAtStart = static_cast<long long>(ctx.focus_id);
        yieldIn.composerOwnsInput = model::composer_holds_keyboard(app->keyboardClaim);
        yieldIn.paneCount = static_cast<int>(app->panes.size());
        yieldIn.ids = composerIdsLast_;
        composerYield_.reconcile(yieldIn);
        if (chat) {
            for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
                if (leaf.group_selected) continue;
                const int i = leaf.pane;
                if (i < 0 || i >= paneCount) continue;
                const float ownH = composerHeights_[static_cast<std::size_t>(i)];
                if (ownH <= 0.0f) continue;
                const RectangleType lr{static_cast<float>(leaf.rect.x),
                                       static_cast<float>(leaf.rect.y),
                                       static_cast<float>(leaf.rect.width),
                                       static_cast<float>(leaf.rect.height)};
                const float composerW =
                    app->companionHost.valid && app->companionHost.pane == i &&
                            app->companionHost.x > lr.x + 1.0f
                        ? app->companionHost.x - lr.x
                        : lr.width;
                const float composerY =
                    app->companionHost.valid && app->companionHost.pane == i &&
                            app->companionHost.x <= lr.x + 1.0f
                        ? app->companionHost.y - ownH
                        : lr.y + lr.height - ownH;
                const PaneTextScope paneText(pane_factor(leaf.mini));
                float drawW = composerW;
                float drawX = lr.x;
                float drawY = composerY;
                if (app->composer_target_for(i).session_id.empty()) {
                    const float stripH = leaf.mini
                        ? shell::strip_height(true)
                        : layout->tabStripHeight;
                    const NewChatForm form = new_chat_form(
                        lr.width, lr.height - stripH, ownH);
                    drawW = form.w;
                    drawX = lr.x + form.x;
                    drawY = lr.y + stripH + form.composer_y;
                }
                render_composer(ctx, uiRoot, *app, i, drawW, ownH,
                                composerKickoff, drawX, drawY);
            }
        } else if (!reservedTab) {
            const PaneTextScope paneText(pane_factor(false));
            render_composer(ctx, uiRoot, *app, app->focusedPane, cr.width,
                            cr.height, composerKickoff, cr.x, cr.y);
        }
    }
    // A file drag over the window lights the pane it would land in, in
    // the tab drop preview's own look. Nothing staged a highlight
    // before, so a drag gave no sign hanabi wanted the file until the
    // chips appeared -- or didn't.
    if (app->fileDropHoverPane >= 0) {
        RectangleType target{layout->workspace.x, layout->workspace.y,
                             layout->workspace.width, layout->workspace.height};
        if (const model::ShellLeaf* leaf =
                shellFrame_.leaf_for_pane(app->fileDropHoverPane);
            chat && leaf != nullptr && !leaf->group_selected)
            target = RectangleType{static_cast<float>(leaf->rect.x),
                                   static_cast<float>(leaf->rect.y),
                                   static_cast<float>(leaf->rect.width),
                                   static_cast<float>(leaf->rect.height)};
        const bool supported = app->fileDropHoverSupported;
        div(ctx, mk(uiRoot, 2791),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(target.width), pixels(target.height)})
                .with_absolute_position()
                .with_translate(target.x, target.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(9)
                .with_on_draw_fg([target, supported](RectangleType) {
                    theme::Color tint =
                        supported ? theme::accent() : theme::text_secondary();
                    tint.a = 46;
                    shell::draw_rounded(target, theme::radius::kWindowFrame, tint);
                    if (supported)
                        shell::draw_focus_ring(target, theme::radius::kWindowFrame);
                })
                .with_debug_name("file_drop_hover"));
    }
    render_message_menu(ctx, uiRoot, *app);
}

MainPaneSystem::RoutedSubmission MainPaneSystem::route_submission(
    AppComponent& app, AppComponent::ComposerSubmission submitted) {
    RoutedSubmission out;
    const api::OutgoingTarget target = submitted.message.target;
    const int paneIndex = app.clamp_pane(target.pane_index);
    const Pane& owner = app.panes[static_cast<std::size_t>(paneIndex)];
    const api::Client* sending = target.session_id.empty()
                                     ? app.client.get()
                                     : app.client_for(target.session_id);
    const bool canSend = sending && sending->supports_send();
    const bool canStream = sending && sending->supports_stream();
    const ecs::model::Brake submittedBrake = ecs::model::brake_for(
        target.session_id, app.find_summary(target.session_id),
        owner.openSession &&
                owner.openSession->summary.id == target.session_id
            ? &*owner.openSession
            : nullptr);
    // A CREATE ALREADY IN FLIGHT REFUSES A SECOND ONE. Send is
    // disabled while one runs, but Enter reached this router anyway,
    // and the loader only guards `!kickoffPending` -- so the second
    // request sat in requestKickoff and fired the moment the first
    // finished. Two presses, two conversations. The text is handed
    // back rather than swallowed, and the reason is said out loud.
    const bool createInFlight =
        target.session_id.empty() && app.kickoffPending;
    // Delivering the queue is an interrupt aimed at what the server
    // already holds. A row the server just confirmed counts before
    // the pane's older snapshot catches up. One still travelling
    // can't be delivered yet, because interrupting ahead of its send
    // would deliver a queue it hasn't joined -- so the press is
    // remembered and the loader delivers once the sends settle,
    // instead of the press vanishing while the row sat there.
    const auto deliver_queue = [&] {
        bool confirmedWaiting = false;
        bool travelling = false;
        for (const auto& q : app.pendingSendQueue) {
            if (q.sessionId != target.session_id) continue;
            confirmedWaiting = confirmedWaiting || q.confirmed;
            travelling = travelling || (q.outgoing && !q.confirmed);
        }
        const bool serverQueue =
            owner.openSession && !owner.openSession->queue.empty();
        if (!target.session_id.empty() && owner.openSession && travelling) {
            auto& deferred = app.deliverWhenQueued[target.session_id];
            deferred.pane = paneIndex;
            deferred.hadQueue = deferred.hadQueue || serverQueue || confirmedWaiting;
        } else if (!target.session_id.empty() && owner.openSession &&
                   (serverQueue || confirmedWaiting)) {
            app.requestInterruptId = target.session_id;
            app.requestInterruptPane = paneIndex;
        }
    };
    // Control-Return steers the queued message now and sends nothing
    // of the draft, so it stands ahead of the secret guard too: a key
    // sitting in a half-written follow-up isn't travelling, and
    // quarantining it shouldn't cost the queue its delivery. With
    // nothing queued the press does nothing, rather than falling
    // through to an ordinary send nobody asked for.
    if (submitted.chord == AppComponent::SendChord::SteerQueued) {
        if (!submittedBrake.refuses_input) deliver_queue();
        return out;
    }
    // The router is where Return, the send chords and the early-send
    // path meet, so the secret guard stands here as well as on the
    // button. A submission can carry a key the composer hasn't drawn
    // yet -- Return on the frame a paste landed -- and a chip already
    // standing blocks the rest until the reader removes it. Either
    // way nothing is sent, queued or run as a command, and the cleaned
    // words go back in the box.
    {
        auto& state = staged_state(target);
        auto held = hanabi::redact::quarantine_secrets(submitted.message.text);
        if (!held.labels.empty() || !state.heldSecrets.empty()) {
            state.heldSecrets.insert(
                state.heldSecrets.end(),
                std::make_move_iterator(held.labels.begin()),
                std::make_move_iterator(held.labels.end()));
            state.replyDraft = held.text;
            out.field = {{target, held.text}};
            return out;
        }
    }
    if (createInFlight) {
        staged_state(target).replyDraft = submitted.message.text;
        app.composerRestore.target = target;
        app.composerRestore.notice =
            "Still starting this conversation \xe2\x80\x94 nothing is "
            "sent until it exists.";
        app.composerRestore.offerRetry = false;
        app.composerRestore.adopted = false;
    } else if (!submittedBrake.refuses_input &&
        (submitted.destination.has_value() ||
         submitted.chord != AppComponent::SendChord::None ||
         hanabi::enter_sends(Settings::get().get_send_key(),
                             submitted.withCmd, submitted.withShift,
                             submitted.withOption))) {
        submitted.message.apply = hanabi::send_chords::boundary(
            hanabi::send_chords::mode_from_key(Settings::get().get_apply_mode()),
            submitted.chord, !target.session_id.empty() && running_for(app, target),
            Settings::get().get_send_chords(),
            staged_state(target).editingQueued != 0);
        if (submitted.message.text.empty() && submitted.message.attachments.empty()) {
            // Return on an empty box delivers the queue. The
            // advancing chords don't navigate here: nothing was sent,
            // so there's no send to move on from.
            deliver_queue();
        } else if ((staged_state(target).editingQueued == 0 && staged_state(target).slashArmed &&
             hanabi::slash::is_command_text(submitted.message.text) &&
             !hanabi::slash::sends_as_text(submitted.message.text, app.slashMenuOpen)) ||
            (app.mentionMenuOpen && app.mentionMenuPane == paneIndex &&
             hanabi::mention::span_start(submitted.message.text))) {
            out.slash = std::move(submitted);
        } else if (model::PaneState& qs = staged_state(target);
                   qs.editingQueued != 0 && app.held_edit(target.session_id) != nullptr) {
            // Return puts the edit back on the queue.
            const std::string text = submitted.message.text;
            const std::string stashed = qs.stashedDraft;
            qs.editingQueued = 0;
            qs.walkIndex = 0;
            close_queued_edit(app, target, text, true);
            qs.replyDraft = stashed;
            out.field = {{target, stashed}};
            app.raise_toast("Queued message updated", std::string(),
                            AppComponent::ToastUndo::None);
        } else if (canStream || canSend) {
            // Where this send leaves you is read BEFORE it leaves.
            // Sending touches the thread, and a list re-sorted by that
            // touch would put "next" somewhere the reader never saw;
            // the order they were looking at when they pressed is the
            // one the chord promised.
            using namespace hanabi::send_chords;
            const Place place{target.session_id.empty(),
                              !target.session_id.empty() && running_for(app, target),
                              false,
                              Settings::get().get_send_key() ==
                                  hanabi::kSendKeyCmdReturn,
                              false};
            Destination where = submitted.destination.value_or(
                Settings::get().get_send_chords()
                    ? destination(submitted.chord, place)
                    : Destination::Stay);
            // A named command can ask for a place that isn't here.
            if (place.draft && (where == Destination::NextThread ||
                                where == Destination::NewThread))
                where = Destination::Background;
            if (!place.draft && where == Destination::Background)
                where = Destination::Stay;
            Next following;
            if (where == Destination::NextThread) {
                model::VisibilityRules rules;
                rules.showHidden = Settings::get().get_show_hidden_sessions();
                rules.hidePattern = Settings::get().get_hide_sessions_matching();
                rules.showAutomation = app.showAutomation;
                std::vector<std::string> order;
                for (const auto* row : model::conversation_order(app.sessions, rules))
                    order.push_back(row->id);
                following = next_thread(order, target.session_id);
                if (!following.found) where = Destination::Stay;
            }
            remember_composer_snapshot(submitted.message);
            consume_composer_snapshot(submitted.message);
            if (target.session_id.empty()) {
                Pane& launching = app.panes[static_cast<std::size_t>(paneIndex)];
                if (launching.nextAutocompactPct > 0 && submitted.message.launch.autocompactPct == 0)
                    submitted.message.launch.autocompactPct = launching.nextAutocompactPct;
                // A background start leaves the same setup standing for
                // the fresh draft: the harness, Space and folder
                // choices already stay, the loader keeps the staged
                // nodes, and the compaction boundary stays here. The
                // name and the Sensitive choice don't -- those belong
                // to the thread that was just started, not the next.
                if (where != Destination::Background) launching.nextAutocompactPct = 0;
                if (!app.slashTitle.empty()) {
                    app.newThreadName = app.slashTitle;
                    app.slashTitle.clear();
                }
                submitted.message.stay_on_draft = where == Destination::Background;
                app.request_kickoff(std::move(submitted.message));
                if (where == Destination::Background) app.newThreadName.clear();
            } else {
                dispatch_message(app, std::move(submitted.message));
            }
            hanabi::send_diag::mark("routed");
            out.field = {{target, std::string()}};
            // Only a send that left moves you. A slash command, a
            // queued edit and an empty box all returned above, so
            // none of them can open a thread nobody sent from.
            if (where == Destination::NextThread && !following.id.empty()) {
                app.focusedPane = paneIndex;
                app.requestOpenTab = following.id;
                app.requestOpenTabPane = paneIndex;
                app.request_composer_focus();
            } else if (where == Destination::NewThread ||
                       (where == Destination::NextThread && following.id.empty())) {
                // Past the last thread, next is a new one.
                app.focusedPane = paneIndex;
                app.requestNewThread = true;
            } else if (where == Destination::Background) {
                app.request_composer_focus();
            }
        }
    }
    return out;
}

void MainPaneSystem::route_early_send(AppComponent& app, afterhours::EntityID focusId) {
    // The modifiers Return arrived with (return_keys.h), read
    // every frame: this read is what drops a latch whose press a
    // menu ate, and polling the keys here instead is how a
    // Shift+Return whose Shift rode only on the event got sent.
    const hanabi::return_keys::Modifiers mods =
        hanabi::return_keys::current();
    app.enterConsumedBySend = false;
    if (app.composerSubmit) {
        auto routed = route_submission(
            app, std::move(*app.composerSubmit));
        app.composerSubmit = std::move(routed.slash);
        if (routed.field)
            set_composer_field(app, routed.field->first,
                               routed.field->second);
        if (app.composerSubmit) return;
    }
    if (!hanabi::keys::pressed(hanabi::keys::kEnter) || app.slashMenuOpen ||
        app.mentionMenuOpen)
        return;
    // The same return rule the widget reads, modifiers and all.
    // Option-Return breaks the line, so taking it here would send a
    // draft somebody was still writing; Command-Option remains a
    // send chord because enter_sends says so in one place.
    // Control-Return stands outside that rule: it delivers the queue
    // and sends nothing, so whichever key sends shouldn't decide
    // whether the queue can be steered.
    const bool chordsOn = Settings::get().get_send_chords();
    const auto earlyChord = chordsOn
        ? hanabi::send_chords::classify(mods.cmd, mods.ctrl, mods.shift,
                                        mods.option)
        : hanabi::send_chords::Chord::None;
    if (earlyChord != hanabi::send_chords::Chord::SteerQueued &&
        !hanabi::enter_sends(Settings::get().get_send_key(), mods.cmd,
                             mods.shift, mods.option))
        return;
    if (!model::composer_holds_keyboard(app.keyboardClaim) ||
        !caret_in_composer(focusId))
        return;
    // A menu, picker, sheet or ask can own Return while the caret
    // is still sitting in the composer behind it. Only the ordinary
    // list-cursor state leaves Return to the field.
    const auto* strip = find_singleton<TabStripComponent>();
    if (hanabi::activate::resolve(activate_surfaces(
            app, strip != nullptr && strip->menuOpen)) !=
        hanabi::activate::Intent::ListCursor)
        return;
    for (int key = 32; key < 340; ++key) {
        if (key == hanabi::keys::kEnter) continue;
        if (hanabi::keys::pressed(key)) return;
    }
    // Which composer has the caret, by the entities last frame's
    // build filed.
    int paneIndex = -1;
    std::string text;
    for (std::size_t i = 0; i < app.composerFieldEntities.size(); ++i) {
        auto ent = afterhours::ui::UICollectionHolder::getEntityForID(
            static_cast<afterhours::EntityID>(app.composerFieldEntities[i]));
        if (!ent.valid() || !is_composer_field(**ent)) continue;
        const auto& st =
            ent->get<afterhours::text_input::HasTextAreaState>();
        if (!st.is_focused || st.disabled || st.readonly) continue;
        paneIndex = static_cast<int>(i);
        text = st.text();
        break;
    }
    if (paneIndex < 0) return;
    while (!text.empty() &&
           (text.back() == '\n' || text.back() == '\r' ||
            text.back() == ' '))
        text.pop_back();
    const api::OutgoingTarget target = app.composer_target_for(paneIndex);
    // A command is the composer's, not a message's.
    auto& state = staged_state(target);
    // The field and this target's draft agreed at the end of last
    // frame's build. If they don't now, the pane changed threads
    // or a seed is waiting, and only the build knows whose words
    // these are.
    {
        std::string draft = state.replyDraft;
        while (!draft.empty() &&
               (draft.back() == '\n' || draft.back() == '\r' ||
                draft.back() == ' '))
            draft.pop_back();
        if (!app.typedSeed.empty() || text != draft) return;
    }
    if (earlyChord != hanabi::send_chords::Chord::SteerQueued &&
        state.editingQueued == 0 && state.slashArmed &&
        hanabi::slash::is_command_text(text) &&
        !hanabi::slash::sends_as_text(text, app.slashMenuOpen))
        return;
    hanabi::send_diag::mark("enter");
    AppComponent::ComposerSubmission submitted;
    submitted.message =
        snapshot_composer_message(app, std::move(text), target);
    submitted.withCmd = mods.cmd;
    submitted.withShift = mods.shift;
    submitted.withOption = mods.option;
    submitted.chord = earlyChord;
    auto routed = route_submission(app, std::move(submitted));
    if (routed.slash) {
        app.composerSubmit = std::move(routed.slash);
        return;
    }
    // The field will see Return later this frame and submit what
    // it holds by then, which is nothing. Empty Return delivers
    // the queue, so the listener has to know this one was spent.
    app.enterConsumedBySend = true;
    if (routed.field)
        set_composer_field(app, routed.field->first,
                           routed.field->second);
}

void MainPaneSystem::header(UIContext<InputAction>& ctx, Entity& parent,
                   const std::string& title, const std::string& sub,
                   float titlePx) {
    auto h = div(ctx, mk(parent, 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kPageHeaderH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            // Left inset == kContentInset so the view title lines up exactly
            // with the section labels + cards in its scroll body (was 20 vs
            // the body's 24 — a 4px title/content misalignment on every
            // digest view). Right uses the same inset for symmetry.
            .with_padding(Padding{.top = pixels(14),
                                  .right = pixels(kContentInset),
                                  .bottom = pixels(theme::chrome::SPACE_2),
                                  .left = pixels(kContentInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("main_header"));
    div(ctx, mk(h.ent(), 1),
        ComponentConfig{}
            .with_label(fmtutil::ellipsize(title, 48))
            .with_size(ComponentSize{percent(0.7f), pixels(24)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(titlePx)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("main_title"));
    if (!sub.empty()) {
        div(ctx, mk(h.ent(), 2),
            ComponentConfig{}
                .with_label(sub)
                .with_size(ComponentSize{percent(0.3f), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name("main_sub"));
    }
}

float MainPaneSystem::connecting_banner(UIContext<InputAction>& ctx, Entity& parent,
                               Pane& pane, float paneW) {
    namespace chrome = hanabi::transcript_chrome;
    std::int64_t at = pane.openSession->summary.updated_at;
    if (at <= 0 && !pane.openSession->messages.empty())
        at = pane.openSession->messages.back().created_at;
    auto band = div(ctx, mk(parent, 39),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(chrome::kConnectingH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(16), .left = pixels(12)})
            .with_custom_background(theme::header())
            .with_roundness(0.0f)
            .with_render_layer(2)
            // The banner and the header under it share the header
            // ground, so without this hairline they read as one 71pt
            // band and the connection state loses its edge.
            .with_on_draw_fg([](RectangleType r) {
                afterhours::draw_rectangle(
                    {r.x, r.y + r.height - 1.0f, r.width, 1.0f},
                    theme::hairline_on(theme::header()));
            })
            .with_debug_name("connecting_banner"));
    div(ctx, mk(band.ent(), 1), ComponentConfig{}
        .with_size(ComponentSize{pixels(11), pixels(10)})
        .with_margin(Margin{.right = pixels(6)})
        .with_transparent_bg().with_roundness(0.0f)
        .with_on_draw_fg([](RectangleType r) {
            hanabi::status_glyph::draw_banner_ellipsis(
                r.x + r.width * 0.5f, r.y + r.height * 0.5f + 4.0f,
                theme::over_opacity(theme::roles().stamp, theme::header(), 0.60),
                capture_clock::anim_time(afterhours::graphics::get_time()),
                hanabi::status_mark::faces_motion().reduceMotion);
        })
        .with_debug_name("connecting_ellipsis"));
    const float labelW = std::ceil(
        theme::text_px("Your last copy", theme::type::chrome_points(theme::type::CHROME_BODY_PT)));
    div(ctx, mk(band.ent(), 2), ComponentConfig{}.with_label("Your last copy")
        .with_size(ComponentSize{pixels(labelW), pixels(16)})
        .with_text_inset(0.0f, 0.0f).with_transparent_bg()
        .with_custom_text_color(stamp_ink())
        .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
        .with_alignment(TextAlignment::Left).with_roundness(0.0f)
        .with_debug_name("connecting_label"));
    const std::string age =
        chrome::updated_label(at, capture_clock::display_now());
    if (!age.empty())
        // Whatever the padding, ellipsis and label leave. Guessing
        // 180 for that sum left the age 53pt in from the right at
        // 720pt, and further in wherever the label measured less.
    {
        auto ageRow = div(ctx, mk(band.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(std::max(40.0f, paneW - 12.0f - 11.0f - 6.0f - labelW - 16.0f)), pixels(16)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("connecting_age"));
        hanabi::a11y::set_name(ageRow.ent(), age, hanabi::a11y::Role::None);
        numeric_text::render(ctx, ageRow.ent(), age, 16.0f, stamp_ink(),
                             theme::type::CHROME_BODY_PT, false);
    }
    return chrome::kConnectingH;
}

void MainPaneSystem::earlier_history_row(UIContext<InputAction>& ctx, Entity& parent,
                                Pane& pane, float colW) {
    namespace chrome = hanabi::transcript_chrome;
    const auto state = chrome::earlier_state(
        pane.hasMoreOlder, pane.loadingOlder, pane.requestLoadOlder);
    if (state == chrome::Earlier::None) return;
    auto row = div(ctx, mk(parent, 29999),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(colW), pixels(chrome::kEarlierRowH)})
            .with_margin(Margin{.bottom = pixels(chrome::kEarlierGap)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name(state == chrome::Earlier::Paging
                                 ? "earlier_history_paging"
                                 : "earlier_history"));
    if (state == chrome::Earlier::Paging) {
        div(ctx, mk(row.ent(), 1), ComponentConfig{}
            .with_size(ComponentSize{pixels(16), pixels(10)})
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([](RectangleType r) {
                hanabi::status_glyph::draw_ellipsis(
                    r.x + r.width * 0.5f, r.y + r.height * 0.5f,
                    theme::over_opacity(theme::roles().stamp, theme::canvas(), 0.55),
                    capture_clock::anim_time(afterhours::graphics::get_time()),
                    hanabi::status_mark::faces_motion().reduceMotion);
            })
            .with_debug_name("earlier_history_ellipsis"));
        return;
    }
    auto load = button(ctx, mk(row.ent(), 1),
        ComponentConfig{}.with_label("Load earlier messages")
            .with_size(ComponentSize{children(), pixels(chrome::kEarlierRowH)})
            .with_text_inset(0.0f, 0.0f).with_transparent_bg()
            .with_custom_hover_bg(theme::over_opacity(theme::roles().tab_ink, theme::canvas(), 0.09))
            .with_custom_text_color(theme::message_link())
            // Chrome, although it stands in the column: loading history
            // is the pane's furniture, not the conversation's words.
            .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
            .with_alignment(TextAlignment::Center)
            .with_corner_radius(6.0f)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_debug_name("earlier_history_load"));
    if (load) pane.requestLoadOlder = true;
}

void MainPaneSystem::jump_to_bottom_button(UIContext<InputAction>& ctx,
                                  Entity& parent, Entity& scrollEnt,
                                  AppComponent& app, Pane& pane,
                                  float paneW, float listTop, float listH,
                                  float pinnedY) {
    const float d = hanabi::transcript::kJumpButtonD;
    const float bx = hanabi::transcript::jump_button_x(paneW);
    const float by = hanabi::transcript::jump_button_y(listTop, listH);
    auto btn = button(ctx, mk(parent, 7300),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(d), pixels(d)})
            .with_absolute_position()
            .with_translate(bx, by)
            .with_custom_background(theme::surface())
            .with_custom_hover_bg(theme::hover_over(theme::surface()))
            .with_border(theme::border(), pixels(1.0f))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.5f)
            .with_render_layer(8)
            .with_on_draw_fg([](RectangleType r) {
                // Down chevron.
                const float cx = r.x + r.width * 0.5f;
                const float cy = r.y + r.height * 0.5f;
                afterhours::draw_line_ex(
                    afterhours::vec2{cx - 5.0f, cy - 2.5f},
                    afterhours::vec2{cx, cy + 3.0f}, 1.8f,
                    theme::text_secondary());
                afterhours::draw_line_ex(
                    afterhours::vec2{cx, cy + 3.0f},
                    afterhours::vec2{cx + 5.0f, cy - 2.5f}, 1.8f,
                    theme::text_secondary());
            })
            .with_debug_name("jump_to_bottom"));
    if (btn && scrollEnt.has<afterhours::ui::HasScrollView>()) {
        auto& sv = scrollEnt.get<afterhours::ui::HasScrollView>();
        sv.scroll_offset.y = pinnedY;
        hanabi::set_scroll_target_y(sv, pinnedY);
        model::FollowMemory& latch = seeded_latch(model::pane_states().touch(
            view_key(app, pane, pane.openSession->summary.id)));
        latch.follow = true;  // asking for the bottom means following it
        model::note_follow_pinned(latch, sv.scroll_offset.y,
                                  sv.scroll_target.y);
        app.focusedPane = pane_index(app, pane);
    }
}

void MainPaneSystem::loading_spinner(UIContext<InputAction>& ctx, Entity& parent,
                            const std::string& caption) {
    auto wrap = div(ctx, mk(parent, 81),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("transcript_loading"));
    div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{
                pixels(hanabi::control::kComfortableHitTarget),
                pixels(hanabi::control::kComfortableHitTarget)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([](RectangleType r) {
                hanabi::status_glyph::draw_spinner(
                    r.x + r.width * 0.5f, r.y + r.height * 0.5f, 9.5f,
                    theme::accent(), theme::panel_bg(),
                    capture_clock::anim_time(
                        afterhours::graphics::get_time()),
                    hanabi::status_mark::faces_motion().reduceMotion);
            })
            .with_debug_name("transcript_loading_ring"));
    div(ctx, mk(wrap.ent(), 2),
        ComponentConfig{}
            .with_label(caption)
            .with_size(ComponentSize{percent(1.0f), pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Center)
            .with_margin(Margin{.top = pixels(10)})
            .with_roundness(0.0f)
            .with_debug_name("transcript_loading_caption"));
}

void MainPaneSystem::panel_placeholder(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                              const std::string& id) {
    const bool catalogLoaded = app.listState == LoadState::Loaded;
    const auto said = model::panel_placeholder(id, catalogLoaded);
    const std::string title =
        said ? std::string(said->title) : std::string(model::reserved_tab_title(id));
    const std::string body = said ? std::string(said->body)
                                  : std::string("This pane isn't built yet. Its place in "
                                                "your layout is kept.");
    auto wrap = div(ctx, mk(parent, 82),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_custom_background(theme::panel_bg())
            .with_roundness(0.0f)
            .with_debug_name("panel_placeholder"));
    div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_label(title)
            .with_size(ComponentSize{percent(1.0f), pixels(24)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::LG)
            .with_alignment(TextAlignment::Center)
            .with_roundness(0.0f)
            .with_debug_name("panel_placeholder_title"));
    if (!body.empty())
        div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}
                .with_label(body)
                .with_size(ComponentSize{percent(1.0f), pixels(20)})
                .with_margin(Margin{.top = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::BODY)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("panel_placeholder_body"));
    if (said && !said->action.empty()) {
        auto action = button(ctx, mk(wrap.ent(), 3),
            hanabi::surface::action_button(140.0f, false, 3)
                .with_label(std::string(said->action))
                .with_margin(Margin{.top = pixels(10)})
                .with_font_size(theme::type::BODY)
                .with_justify_content(JustifyContent::Center)
                .with_debug_name("panel_placeholder_action"));
        if (action) app.requestNewThread = true;
    }
}

void MainPaneSystem::render_web_panel_pane(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent& app, const std::string& tabId,
                                   float paneW, float paneH) {
    const model::WebPanelTab tab =
        model::resolve_web_panel_tab(app.backendSettings, tabId);
    const std::string name =
        "web_panel_" + (tab.payload ? model::web_debug_slug(*tab.payload)
                                    : std::string("unreadable"));
    auto wrap = div(ctx, mk(parent, 89),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_custom_background(theme::panel_bg())
            .with_roundness(0.0f)
            .with_debug_name(name));
    if (!tab.ready()) {
        // The missing Space's manners: the tab doesn't vanish because the
        // file changed, and it doesn't pretend a page is loading either.
        const std::string title =
            tab.state == model::WebPanelTab::State::MissingLink
                ? tab.panel->name + " doesn't have this link anymore."
            : tab.state == model::WebPanelTab::State::MissingPanel
                ? "This panel isn't in your local file."
                : "This panel can't be read.";
        auto body = div(ctx, mk(wrap.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(name + "_missing"));
        div(ctx, mk(body.ent(), 1),
            ComponentConfig{}
                .with_label(title)
                .with_size(ComponentSize{pixels(std::max(40.0f, paneW - 32.0f)), pixels(24)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::LG)
                .with_alignment(TextAlignment::Center)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(name + "_missing_title"));
        div(ctx, mk(body.ent(), 2),
            ComponentConfig{}
                .with_label("Its place in your layout is kept. Put it back in "
                            ".settings.json, or close the tab.")
                .with_size(ComponentSize{pixels(std::max(40.0f, paneW - 32.0f)), pixels(20)})
                .with_margin(Margin{.top = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::BODY)
                .with_alignment(TextAlignment::Center)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(name + "_missing_body"));
        return;
    }

    const std::string key = model::web_mount_key(tabId);
    const auto held = app.webMountStates.find(key);
    const AppComponent::WebMountState state =
        held == app.webMountStates.end() ? AppComponent::WebMountState{}
                                         : held->second;
    auto bar = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(model::kWebPanelNavH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(6), .right = pixels(8)})
            .with_custom_background(theme::header())
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name(name + "_header"));
    const auto nav = [&](int id, const std::string& label, float width,
                         bool live, const std::string& dbg,
                         const std::string& spoken) {
        auto heldButton = button(ctx, mk(bar.ent(), id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(width), pixels(24)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::header()))
                .with_custom_text_color(live ? theme::text_secondary()
                                             : theme::text_tertiary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(live ? afterhours::ui::CursorType::Pointer
                                  : afterhours::ui::CursorType::Default)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_render_layer(2)
                .with_debug_name(dbg));
        hanabi::a11y::set_name(heldButton.ent(), spoken);
        return live && static_cast<bool>(heldButton);
    };
    // No address bar, on purpose: the address is in the local file, and a
    // field showing it would put a sign-in callback's code on screen. No
    // title or close button either, since the strip above already has both.
    if (nav(1, "\xe2\x80\xb9", 30, state.canBack, name + "_back", "Back"))
        hanabi::plugins::native::command(key, "back");
    if (nav(2, "\xe2\x80\xba", 30, state.canForward, name + "_forward", "Forward"))
        hanabi::plugins::native::command(key, "forward");
    if (nav(3, "\xe2\x86\xbb", 30, true, name + "_reload", "Reload"))
        hanabi::plugins::native::command(key, "reload");
    if (nav(4, "Home", 54, true, name + "_home",
            "Back to the page this tab opened"))
        hanabi::plugins::native::command(key, "home");
    // The discoverable way to have two of a thing. It copies the page the
    // view is actually on, so a thread followed from a list gets a pane of
    // its own beside the list rather than replacing it.
    const bool roomy = paneW >= 300.0f;
    if (nav(5, roomy ? "Open another" : "+ Copy", roomy ? 104.0f : 64.0f,
            true, name + "_another",
            "Open another copy of this page in a split"))
        model::request_web_copy_in_split(app, model::web_copy_base(tab, state.url));
    // The body the web view covers. It names what's loading rather than
    // spinning, because a page that's down leaves this on screen, and a
    // headless capture stays honest about the room the page holds.
    div(ctx, mk(wrap.ent(), 2),
        ComponentConfig{}
            .with_label(state.error.empty()
                            ? "Loading " + tab.title + "\xe2\x80\xa6"
                            : tab.title + " couldn't load: " + state.error)
            .with_size(ComponentSize{pixels(std::max(40.0f, paneW - 24.0f)),
                                     pixels(std::max(20.0f, paneH - model::kWebPanelNavH))})
            .with_margin(Margin{.left = pixels(12)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name(name + "_body"));
}


}  // namespace ecs
