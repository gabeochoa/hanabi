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
    if (createInFlight) {
        staged_state(target).replyDraft = submitted.message.text;
        app.composerRestore.target = target;
        app.composerRestore.notice =
            "Still starting this conversation \xe2\x80\x94 nothing is "
            "sent until it exists.";
        app.composerRestore.offerRetry = false;
        app.composerRestore.adopted = false;
    } else if (!submittedBrake.refuses_input &&
        (submitted.chord != AppComponent::SendChord::None ||
         hanabi::enter_sends(Settings::get().get_send_key(),
                             submitted.withCmd, submitted.withShift,
                             submitted.withOption))) {
        submitted.message.apply = hanabi::send_chords::boundary(
            hanabi::send_chords::mode_from_key(Settings::get().get_apply_mode()),
            submitted.chord, !target.session_id.empty() && running_for(app, target),
            Settings::get().get_send_chords(),
            staged_state(target).editingQueued != 0);
        if (submitted.message.text.empty() && submitted.message.attachments.empty()) {
            // Return on an empty box delivers the queue. A row the
            // server just confirmed counts before the pane's older
            // snapshot catches up. One still travelling can't be
            // delivered yet, because interrupting ahead of its
            // send would deliver a queue it hasn't joined -- so
            // the press is remembered and the loader delivers
            // once the sends settle, instead of the press
            // vanishing while the row sat there on screen.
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
                deferred.hadQueue =
                    deferred.hadQueue || serverQueue || confirmedWaiting;
            } else if (!target.session_id.empty() && owner.openSession &&
                       (serverQueue || confirmedWaiting)) {
                app.requestInterruptId = target.session_id;
                app.requestInterruptPane = paneIndex;
            }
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
            remember_composer_snapshot(submitted.message);
            consume_composer_snapshot(submitted.message);
            if (target.session_id.empty()) {
                Pane& launching = app.panes[static_cast<std::size_t>(paneIndex)];
                if (launching.nextAutocompactPct > 0 && submitted.message.launch.autocompactPct == 0)
                    submitted.message.launch.autocompactPct = launching.nextAutocompactPct;
                launching.nextAutocompactPct = 0;
                if (!app.slashTitle.empty()) {
                    app.newThreadName = app.slashTitle;
                    app.slashTitle.clear();
                }
                app.request_kickoff(std::move(submitted.message));
            } else {
                dispatch_message(app, std::move(submitted.message));
            }
            hanabi::send_diag::mark("routed");
            out.field = {{target, std::string()}};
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
    if (!hanabi::enter_sends(Settings::get().get_send_key(), mods.cmd,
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
    if (state.editingQueued == 0 && state.slashArmed &&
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
    if (Settings::get().get_send_chords())
        submitted.chord = hanabi::send_chords::classify(
            mods.cmd_or_ctrl(), mods.shift, mods.option);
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

void MainPaneSystem::render_welcome_pane(UIContext<InputAction>& ctx, Entity& parent,
                                         AppComponent& app, Pane& pane,
                                         float paneW, float paneH) {
    // The reference's first-launch card, measured off the mock capture:
    // 400x440, centred in the pane, a mark over a title and a quiet
    // subtitle, green checks, five dots and one filled button at the
    // bottom right. The words are Hanabi's own, and every claim names
    // something this build actually does -- there's no chat room or
    // second window hiding in the tour.
    struct Page {
        const char* icon;
        const char* title;
        const char* subtitle;
        std::array<const char*, 4> points;
    };
    static constexpr std::array<Page, 5> kPages{{
        {"brand", "Welcome to Hanabi",
         "A native Mac client for long-running conversations",
         {"A tab for each conversation, or a split when two belong together",
          "The sidebar counts the sub-agents still running",
          "Cmd+K reaches any thread, setting or command",
          "Drafts and tabs come back where you left them"}},
        {"plus", "Start the work",
         "A new conversation is one chord away",
         {"Cmd+N opens a new conversation in this window",
          "Pick the model, effort and harness before the first message",
          "Attach files, or paste a screenshot straight into the composer",
          "Name the thread now, or leave the name to the agent"}},
        {"search", "Reach anything",
         "The keyboard knows the way around",
         {"Cmd+K searches threads, settings and commands together",
          "Cmd+F finds a phrase inside the open conversation",
          "Local search can find a half-remembered phrase offline",
          "Every shortcut can be rebound in Settings"}},
        {"subagents", "Watch the work",
         "Long runs stay legible while they happen",
         {"The sidebar groups work by what needs you, what's running and what's done",
          "Tool calls fold into one line until you ask for the detail",
          "Sub-agents keep their own rows, counts and transcripts",
          "Notifications can say when a run is blocked, waiting or finished"}},
        {"sliders", "Steer a run",
         "You don't have to wait for a run to finish",
         {"Send a correction while the agent is still working",
          "Queue a follow-up for the end of the turn instead",
          "Answer questions and approvals where they appear",
          "Change the model or effort from the composer"}},
    }};
    pane.welcomePage = std::clamp(pane.welcomePage, 0, 4);
    const int at = pane.welcomePage;
    const Page& page = kPages[static_cast<std::size_t>(at)];
    auto ground = div(ctx, mk(parent, 83),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
            .with_custom_background(theme::panel_bg())
            .with_roundness(0.0f)
            .with_debug_name("welcome_pane"));
    const float cardW = std::min(400.0f, std::max(240.0f, paneW - 32.0f));
    const float cardH = std::min(440.0f, std::max(300.0f, paneH - 32.0f));
    // A short pane keeps the title, points and controls; the mark is
    // what gives up its room first.
    const float markH = cardH >= 400.0f ? 72.0f : 28.0f;
    auto card = div(ctx, mk(ground.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW), pixels(cardH)})
            .with_absolute_position()
            .with_translate((paneW - cardW) * 0.5f, (paneH - cardH) * 0.5f)
            .with_custom_background(theme::canvas())
            .with_border(theme::over_opacity(theme::text_secondary(),
                                             theme::canvas(), 0.14),
                         pixels(1.0f))
            .with_corner_radius(12.0f)
            .with_debug_name("welcome_card"));
    Entity& c = card.ent();
    div(ctx, mk(c, 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(cardW), pixels(markH)})
            .with_absolute_position().with_translate(0.0f, 28.0f)
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([icon = page.icon](RectangleType r) {
                hanabi::icons::draw_at(icon, r.x + r.width * 0.5f,
                                       r.y + r.height * 0.5f,
                                       std::min(52.0f, r.height), theme::accent());
            })
            .with_debug_name("welcome_mark"));
    const float titleY = 36.0f + markH;
    div(ctx, mk(c, 2),
        ComponentConfig{}
            .with_label(page.title)
            .with_size(ComponentSize{pixels(cardW - 48.0f), pixels(30)})
            .with_absolute_position().with_translate(24.0f, titleY)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::chrome_points(20.0f))
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Center)
            .with_roundness(0.0f).with_debug_name("welcome_title"));
    div(ctx, mk(c, 3),
        ComponentConfig{}
            .with_label(page.subtitle)
            .with_size(ComponentSize{pixels(cardW - 48.0f), pixels(24)})
            .with_absolute_position().with_translate(24.0f, titleY + 32.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::BODY)
            .with_alignment(TextAlignment::Center)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f).with_debug_name("welcome_subtitle"));

    const float pointsY = titleY + 76.0f;
    const float pointsH = std::max(80.0f, cardH - pointsY - 86.0f);
    const float rowH = pointsH / 4.0f;
    for (int i = 0; i < 4; ++i) {
        const float y = pointsY + rowH * static_cast<float>(i);
        div(ctx, mk(c, 10 + i),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(18), pixels(18)})
                .with_absolute_position().with_translate(42.0f, y + 1.0f)
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    afterhours::draw_circle_v({cx, cy}, 7.0f, theme::success());
                    afterhours::draw_line_ex({cx - 3.0f, cy}, {cx - 1.0f, cy + 2.5f},
                                             1.5f, theme::canvas());
                    afterhours::draw_line_ex({cx - 1.0f, cy + 2.5f}, {cx + 3.5f, cy - 3.0f},
                                             1.5f, theme::canvas());
                })
                .with_debug_name("welcome_check_" + std::to_string(i)));
        div(ctx, mk(c, 20 + i),
            ComponentConfig{}
                .with_label(page.points[static_cast<std::size_t>(i)])
                .with_size(ComponentSize{pixels(cardW - 104.0f), pixels(rowH)})
                .with_absolute_position().with_translate(68.0f, y)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_debug_name("welcome_point_" + std::to_string(i)));
    }

    div(ctx, mk(c, 30),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(cardW), pixels(12)})
            .with_absolute_position().with_translate(0.0f, cardH - 72.0f)
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([at](RectangleType r) {
                for (int i = 0; i < 5; ++i) {
                    theme::Color ink = theme::text_secondary();
                    ink.a = static_cast<unsigned char>(ink.a * 0.45f);
                    afterhours::draw_circle_v(
                        {r.x + r.width * 0.5f + static_cast<float>(i - 2) * 14.0f,
                         r.y + r.height * 0.5f},
                        3.0f, i == at ? theme::accent() : ink);
                }
            })
            .with_debug_name("welcome_dots"));
    if (at > 0) {
        auto back = button(ctx, mk(c, 31),
            hanabi::surface::action_button(68.0f, false, 3)
                .with_label("Back")
                .with_size(ComponentSize{pixels(68), pixels(31)})
                .with_absolute_position().with_translate(24.0f, cardH - 52.0f)
                .with_debug_name("welcome_back"));
        if (back) pane.welcomePage = at - 1;
    }
    const bool last = at == 4;
    auto next = button(ctx, mk(c, 32),
        hanabi::surface::action_button(last ? 124.0f : 68.0f, true, 3)
            .with_label(last ? "Start a conversation" : "Next")
            .with_size(ComponentSize{pixels(last ? 124.0f : 68.0f), pixels(31)})
            .with_absolute_position()
            .with_translate(cardW - 24.0f - (last ? 124.0f : 68.0f), cardH - 52.0f)
            .with_debug_name(last ? "welcome_finish" : "welcome_next"));
    if (next) {
        if (last) app.requestNewThread = true;
        else pane.welcomePage = at + 1;
    }
}

void MainPaneSystem::note(UIContext<InputAction>& ctx, Entity& parent,
                 const std::string& text, float paneW, Pane& pane) {
    const float cardW = std::max(40.0f, paneW - 48.0f);
    // A multiplex cell can't hold the sentence and the button side by
    // side: the body was left 24pt wide and drew two letters a line, so
    // a refused pane said nothing a reader could use. Stack them there.
    const bool narrow = cardW < 360.0f;
    auto card = div(ctx, mk(parent, 80),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW), pixels(narrow ? 212.0f : 104.0f)})
            .with_margin(Margin{.top = pixels(24), .right = pixels(24),
                                .left = pixels(24)})
            .with_padding(Padding{.top = pixels(14), .left = pixels(16),
                                  .bottom = pixels(14), .right = pixels(16)})
            .with_custom_background(hanabi::surface::destructive_surface())
            .with_border(theme::destructive(), pixels(1.0f))
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_debug_name("main_error"));
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label("Couldn\xe2\x80\x99t load this conversation")
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(narrow ? 48.0f : 24.0f)})
            .with_transparent_bg()
            .with_custom_text_color(theme::destructive())
            .with_font_size(theme::type::LG)
            .with_text_overflow(TextOverflow::Wrap)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("main_error_title"));
    auto details = div(ctx, mk(card.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(narrow ? 124.0f : 40.0f)})
            .with_margin(Margin{.top = pixels(6)})
            .with_flex_direction(narrow ? FlexDirection::Column : FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(narrow ? AlignItems::FlexStart : AlignItems::Center)
            .with_transparent_bg()
            .with_debug_name("main_error_details"));
    div(ctx, mk(details.ent(), 1),
        ComponentConfig{}
            .with_label(text.empty() ? "Try again in a moment." : text)
            .with_size(ComponentSize{
                pixels(std::max(24.0f, cardW - (narrow ? 32.0f : 126.0f))),
                pixels(narrow ? 84.0f : 40.0f)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_text_overflow(TextOverflow::Wrap)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("main_error_body"));
    auto retry = button(ctx, mk(details.ent(), 2),
        hanabi::surface::action_button(78.0f, false, 2)
            .with_label("Try again")
            .with_margin(narrow ? Margin{.top = pixels(8)}
                                : Margin{.left = pixels(8)})
            .with_font_size(theme::type::SM)
            .with_justify_content(JustifyContent::Center)
            .with_debug_name("main_error_retry"));
    if (retry && !pane.selectedId.empty()) {
        pane.transcriptError.clear();
        pane.transcriptState = LoadState::Loading;
        pane.requestOpenId = pane.selectedId;
    }
}

float MainPaneSystem::fetch_failure_banner(
    UIContext<InputAction>& ctx, Entity& parent, Pane& pane,
    const AppComponent::TranscriptFetchFailure& failure, float paneW) {
    constexpr float kBannerH = 44.0f;
    constexpr float kBannerTop = 12.0f;
    constexpr float kRetryW = 66.0f;
    const float cardW = std::max(40.0f, paneW - 48.0f);
    const bool hasRows =
        pane.openSession && !pane.openSession->messages.empty();
    const bool pending = pane.transcriptPending || pane.diskReadPending ||
                         pane.transcriptFetchWaitsForDisk ||
                         !pane.requestOpenId.empty() ||
                         pane.loadingOlder || pane.requestLoadOlder;
    auto card = div(ctx, mk(parent, 82),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW), pixels(kBannerH)})
            .with_margin(Margin{.top = pixels(kBannerTop),
                                .right = pixels(24), .left = pixels(24)})
            .with_padding(Padding{.top = pixels(8), .left = pixels(12),
                                  .bottom = pixels(8), .right = pixels(8)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_custom_background(hanabi::surface::destructive_surface())
            .with_border(theme::destructive(), pixels(1.0f))
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_debug_name("main_fetch_error"));
    auto text = div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label(hasRows ? failure.why +
                                      "  \xc2\xb7  showing the last copy hanabi saved"
                                : failure.why)
            .with_size(ComponentSize{
                pixels(std::max(24.0f, cardW - 20.0f - kRetryW - 8.0f)),
                pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::destructive())
            .with_font_size(theme::type::SM)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("main_fetch_error_text"));
    hanabi::a11y::set_name(text.ent(), failure.why, hanabi::a11y::Role::Row);
    hanabi::control::State retryState;
    retryState.disabled = pending;
    auto retryCfg = hanabi::surface::action_button(kRetryW, false, 2,
                                                    retryState);
    retryCfg.with_size(ComponentSize{pixels(kRetryW), pixels(28)});
    const bool retry = button(ctx, mk(card.ent(), 2),
        retryCfg.with_label("Retry")
            .with_margin(Margin{.left = pixels(8)})
            .with_font_size(theme::type::SM)
            .with_justify_content(JustifyContent::Center)
            .with_debug_name("main_fetch_retry"));
    if (retry && !pending && !pane.selectedId.empty()) {
        if (failure.history && pane.openSession && pane.hasMoreOlder) {
            pane.requestLoadOlder = true;
        } else {
            // A fresh window may still fold to an empty tail. Let the
            // pane make its one automatic history ask again, because
            // the reader explicitly retried the open.
            pane.emptyTailHistoryId.clear();
            pane.transcriptState = LoadState::Loading;
            pane.requestOpenBypassesCache = true;
            pane.requestOpenId = pane.selectedId;
        }
    }
    return kBannerH + kBannerTop;
}

void MainPaneSystem::empty_state(UIContext<InputAction>& ctx, Entity& parent,
                        EmptyGlyph glyph, const std::string& title,
                        const std::string& detail, float paneW,
                        float paneH) {
    const char* icon = glyph == EmptyGlyph::Check    ? "check"
                       : glyph == EmptyGlyph::Star   ? "star"
                       : glyph == EmptyGlyph::Archive ? "archive"
                                                       : "layers";
    board_ui::empty_state(ctx, parent, 80, paneW, paneH - kPageHeaderH, icon,
                          title, detail, "empty_state");
}

void MainPaneSystem::home_cards(UIContext<InputAction>& ctx, Entity& wrap,
                AppComponent& app,
                const std::vector<const api::SessionSummary*>& rows,
                size_t cap, float cardW, bool emphasizeMeta, bool grouped,
                int spacerBase, int& shown, float viewH, float offsetY,
                float targetY) {
    const size_t n = std::min(rows.size(), cap);
    if (n == 0) return;
    pitches_.clear();
    pitches_.reserve(n);
    for (size_t k = 0; k < n; ++k)
        pitches_.push_back(
            digest::card_pitch(*rows[k], grouped, subScratch_));

    const float sectionY = listY_ - kListTopPad;
    for (size_t k = 0; k < n; ++k) {
        const float h = pitches_[k];
        listRows_.push_back(rows[k]->id);
        if (!app.listCursorId.empty() && rows[k]->id == app.listCursorId) {
            listCursorY_ = listY_;
            listCursorH_ = h;
        }
        list_extent(h);
    }

    const digest::CardWindow win = digest::section_window(
        static_cast<int>(n),
        [this](int k) { return pitches_[static_cast<size_t>(k)]; }, viewH,
        offsetY, targetY, sectionY);

    const int base = homeMatched_;
    homeMatched_ += static_cast<int>(n);
    if (win.built() > 0 && homeFirstBuilt_ < 0)
        homeFirstBuilt_ = base + win.first;

    card_spacer(ctx, wrap, spacerBase, win.above);
    for (int k = win.first; k < win.last; ++k)
        digest_card(ctx, wrap, ++shown, *rows[static_cast<size_t>(k)], app,
                    emphasizeMeta, cardW, grouped, false);
    card_spacer(ctx, wrap, spacerBase + 1, win.below);
}

std::string MainPaneSystem::normalize_md_lines(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    size_t i = 0;
    bool inFence = false;
    while (i <= in.size()) {
        size_t nl = in.find('\n', i);
        size_t end = (nl == std::string::npos) ? in.size() : nl;
        std::string line = in.substr(i, end - i);
        if (is_code_fence(line)) inFence = !inFence;
        if (inFence || is_code_fence(line)) {
            out += line;
            if (nl == std::string::npos) break;
            out += '\n';
            i = nl + 1;
            continue;
        }
        // leading spaces (preserve indent for nested lists)
        size_t s = 0;
        while (s < line.size() && line[s] == ' ') ++s;
        const std::string indent = line.substr(0, s);
        const std::string rest = line.substr(s);
        // bullet: "- x" / "* x" / "+ x"  (marker + at least one space)
        if (rest.size() >= 2 && (rest[0] == '-' || rest[0] == '*' ||
                                 rest[0] == '+') &&
            rest[1] == ' ') {
            line = indent + "\xe2\x80\xa2  " + rest.substr(2);
        } else if (rest == "---" || rest == "***" || rest == "___" ||
                   rest == "----" || rest == "-----") {
            // horizontal rule -> a light dashed line
            line = "\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94"
                   "\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94\xe2\x80\x94";
        }
        out += line;
        if (nl == std::string::npos) break;
        out += '\n';
        i = nl + 1;
    }
    return out;
}

void MainPaneSystem::digest_card(UIContext<InputAction>& ctx, Entity& parent, int id,
                 const api::SessionSummary& s, AppComponent& app,
                 bool emphasizeMeta, float cardWidthPx,
                 bool grouped, bool trackCursor) {
    // The card is a raised surface (panel_bg_2, one step ELEVATED above the
    // pane's panel_bg) plus a hairline border so it reads as floating above
    // the pane in BOTH modes — in light the border is what sells the lift
    // (panel_bg_2 is a hair darker than the white pane, so fill alone would
    // read recessed). Consistent 14/16 padding keeps text off the edges.
    // Compute the sub-line ONCE up front so the layout can adapt to it.
    // On a real backend a card has no rich preview, so the sub-line is just
    // a bare relative age ("1h") — putting that alone on its own row wastes
    // ~half the card and makes a preview-less list look empty (the owner: "the
    // spacing is messed up"). So: a SPARSE sub-line (short, no " · " detail —
    // essentially just an age) rides INLINE on the title row, right-aligned,
    // and the card collapses to a single tight row. A RICH sub-line (mock
    // preview, or a state+detail line) keeps the roomier two-line card.
    std::string subScratch;
    const std::string_view subLine = digest::sub_line(s, grouped, subScratch);
    const bool sparseSub = digest::sub_is_sparse(subLine);
    const float cardH = digest::card_body_height(subLine);

    // Every card in every list comes through here, so this is where the
    // keyboard cursor is both drawn and counted: the order below IS the
    // order on screen. The cursor row wears the hover surface plus an
    // accent border — a keyboard hover, reading like the mouse one.
    const bool onCursor = !app.listCursorId.empty() && s.id == app.listCursorId;
    if (trackCursor) {
        listRows_.push_back(s.id);
        if (onCursor) {
            listCursorY_ = listY_;
            listCursorH_ = digest::card_pitch(subLine);
        }
        list_extent(digest::card_pitch(subLine));
    }

    auto card = div(ctx, mk(parent, 100 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(cardH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(digest::kCardMarginTop),
                                .right = pixels(0),
                                .bottom = pixels(digest::kCardMarginBot),
                                .left = pixels(0)})
            .with_padding(Padding{.top = pixels(7), .right = pixels(16),
                                  .bottom = pixels(7), .left = pixels(16)})
            .with_custom_background(onCursor
                                        ? theme::hover_over(theme::chrome::raised())
                                        : theme::chrome::raised())
            .with_border(onCursor ? theme::accent() : theme::border_raised(),
                         pixels(1.0f))
            .with_custom_hover_bg(theme::hover_over(theme::chrome::raised()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(theme::layout::ROUNDNESS_BOX)
            .with_debug_name("digest_card"));
    card.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (card.ent().get<afterhours::ui::HasClickListener>().down)
        app.requestOpenTab = s.id;

    // The same context menu the sidebar row has, on the same state — a
    // session's menu should follow the session, and an archived thread has
    // no sidebar row left to right-click, so this is the only way back.
    // SidebarSystem draws it; it runs before this one, so the menu appears
    // on the next frame.
    if (ctx.is_right_click(card.ent().id)) {
        app.rowMenuOpen = true;
        app.rowMenuSessionId = s.id;
        app.rowMenuX = ctx.mouse.pos.x;
        app.rowMenuY = ctx.mouse.pos.y;
    }

    // Title row: name (grows) + tag chip pinned right, both vertically
    // centered. space-between pushes the chip to the trailing edge so it
    // sits consistently top-right rather than floating mid-card.
    auto top = div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(18)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::SpaceBetween)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("dc_top"));
    // In a grouped section the header already names (and colors) the state,
    // so we suppress the per-card chip to kill the "N identical chips" noise
    // (v5 #4). The title then gets the full card width.
    const bool hasTag = has_chip(s) && !grouped;
    // A sparse card rides its age inline on the title row (right-aligned),
    // so the title leaves room for it; otherwise the title (or title+chip)
    // owns the row and the age/preview sits on the second line.
    const float titleFrac = hasTag ? 0.78f : (sparseSub && !subLine.empty()
                                                  ? 0.82f
                                                  : 1.0f);
    // Decouple truncation from a fixed char cap: budget from the card's
    // REAL available title width so a wide card fills its line before
    // ellipsizing (defect #4). Fall back to the old 40-char cap only when
    // the caller didn't pass a width (keeps other call sites unchanged).
    const std::string& title = card_title(s.title, cardWidthPx, titleFrac);
    div(ctx, mk(top.ent(), 1),
        ComponentConfig{}
            .with_label(title)
            .with_size(ComponentSize{percent(titleFrac), pixels(18)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::TITLE)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("dc_name"));
    if (hasTag) {
        div(ctx, mk(top.ent(), 2),
            ComponentConfig{}
                .with_label(chip_label(s))
                .with_size(ComponentSize{children(), pixels(16)})
                .with_padding(Padding{.top = pixels(2), .right = pixels(7),
                                      .bottom = pixels(2),
                                      .left = pixels(7)})
                .with_custom_background(chip_bg(s))
                .with_custom_text_color(chip_fg(s))
                .with_font_size(theme::type::CHIP)
                .with_alignment(TextAlignment::Center)
                .with_roundness(theme::layout::ROUNDNESS_BADGE)
                .with_debug_name("dc_tag"));
    } else if (sparseSub && !subLine.empty()) {
        // Sparse card: the age rides here, right-aligned on the title row,
        // instead of alone on a wasted second line. Muted so the title leads.
        div(ctx, mk(top.ent(), 2),
            ComponentConfig(subLine)
                .with_size(ComponentSize{percent(0.16f), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name("dc_age_inline"));
    }

    // Second line: only for a RICH sub-line (mock preview, or a state+detail
    // line). A sparse card already showed its age inline above, so it has no
    // second row — keeping preview-less real-backend cards tight (~34px)
    // instead of a title over a mostly-empty slab.
    if (!sparseSub) {
        const theme::Color ink = emphasizeMeta ? theme::text_primary()
                                               : theme::text_secondary();
        if (!bidi::needs_bidi(subLine)) {
            div(ctx, mk(card.ent(), 2),
                ComponentConfig(subLine)
                    .with_size(ComponentSize{percent(1.0f), pixels(16)})
                    .with_margin(Margin{.top = pixels(3), .right = pixels(0),
                                        .bottom = pixels(0), .left = pixels(0)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("dc_sub"));
        } else {
            // The library reverses every word in a label holding Arabic
            // and orders Hebrew not at all, so a mixed preview becomes a
            // row of runs in visual order instead (ecs/bidi_preview.h).
            // Each Arabic run is pure enough for the library's shaper to
            // be right about it, which is the whole trick. The row keeps
            // the label's box and clip, and the 5pt text inset becomes
            // padding so the line still starts under the title.
            auto row = div(ctx, mk(card.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(16)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_margin(Margin{.top = pixels(3), .right = pixels(0),
                                        .bottom = pixels(0), .left = pixels(0)})
                    .with_padding(Padding{.left = pixels(5)})
                    .with_transparent_bg()
                    .with_overflow(Overflow::Hidden)
                    .with_roundness(0.0f)
                    .with_debug_name("dc_sub"));
            hanabi::a11y::set_name(row.ent(), std::string(subLine),
                                   hanabi::a11y::Role::None);
            const auto& runs = bidi::preview_runs(subLine);
            // A preview can alternate direction for thousands of
            // characters and the row shows one clipped line of it, so
            // the runs past a generous screenful aren't built.
            const size_t shown = std::min<size_t>(runs.size(), 64);
            for (size_t i = 0; i < shown; ++i)
                div(ctx, mk(row.ent(), 1 + static_cast<int>(i)),
                    ComponentConfig{}
                        .with_label(runs[i].text)
                        .with_size(ComponentSize{children(), pixels(16)})
                        .with_text_inset(0.0f, 0.0f)
                        .with_transparent_bg()
                        .with_custom_text_color(ink)
                        .with_font_size(theme::type::MD)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_debug_name("dc_sub_run"));
        }
    }
}

void MainPaneSystem::render_home(UIContext<InputAction>& ctx, Entity& parent,
                 AppComponent& app, float paneW, float paneH) {
    hanabi::prof::tick("home.frames");
    header(ctx, parent, "Home", "", theme::type::H1);

    // The composer is rendered ONCE at the pane level (always visible), so
    // Home just fills its content height with the digest list.
    float listH = paneH - kPageHeaderH;
    if (listH < 40.0f) listH = 40.0f;
    auto scroll = div(ctx, mk(parent, 2),
        preset::ScrollPanel()
            .with_size(ComponentSize{percent(1.0f), pixels(listH)})
            .with_custom_background(theme::chrome::content())
            .with_padding(Padding{.top = pixels(6), .right = pixels(24),
                                  .bottom = pixels(6), .left = pixels(24)})
            .with_debug_name("home_scroll"));
    // (scrollbar now drawn by afterhours)
    hanabi::apply_scroll_prefs(scroll.ent());

    // Coming back to Home keeps your place (ui/scroll_memory.h,
    // afterhours_gaps.md #163).
    keep_place(scroll.ent(), homeScroll_, 0);
    float homeViewH = 0.0f, homeOffsetY = 0.0f, homeTargetY = 0.0f;
    if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
        const auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
        homeViewH = sv.viewport_or_zero().y;
        homeOffsetY = sv.scroll_offset.y;
        homeTargetY = sv.scroll_target.y;
    }
    if (homeViewH <= 0.0f) homeViewH = listH;
    homeMatched_ = 0;
    homeFirstBuilt_ = -1;

    Entity& wrap = centered_wrap(ctx, scroll.ent(), 9000, paneW - 48.0f);
    const float cardW = wrap_width(paneW);

    // COLD-CACHE LOADING STATE. On a true-cold launch (no on-disk cache yet)
    // over a slow network, the list fetch can take several seconds. Without
    // this the pane fell through to the "You're all caught up" empty state —
    // a FALSE "nothing to do" flashed for the whole fetch (the owner: slow to
    // open / looks frozen). Instead, while the list is genuinely loading and
    // we have nothing to show yet, render calm skeleton placeholder rows so
    // the app reads as "loading" rather than empty. (A WARM launch paints the
    // stale disk cache instantly, so sessions is non-empty and this is
    // skipped — this only bites the first-ever launch.)
    const bool noRows = app.catalog_size() == 0;
    if (noRows && app.listState == LoadState::Loading) {
        for (int k = 0; k < 6; ++k) skeleton_card(ctx, wrap, k);
        return;
    }
    // A list that FAILED with nothing to show is not "all caught up" --
    // that sentence was the empty state lying about an error. It says
    // what happened, in words (signed out is never a status code), and
    // offers the one move: try again (iss-xxxx).
    if (noRows && app.listState == LoadState::Error) {
        list_failure_card(ctx, wrap, app, paneW - 48.0f);
        return;
    }

    homeBuckets_.update(app.sessionCatalogRevision, app.sessions);
    const auto& waiting = homeBuckets_.waiting();
    const auto& finished = homeBuckets_.finished();
    const auto& selfRunning = homeBuckets_.running();
    const auto& recent = homeBuckets_.recent();
    const bool anyAttention =
        !waiting.empty() || !finished.empty() || !selfRunning.empty();

    int shown = 0;
    bool first = true;  // tracks the first rendered section (tighter top).
    // Every section on this pane renders at most kMaxSection cards.
    //
    // Recent has been capped since it was written, on the reasoning that a
    // huge list must not build hundreds of cards. The three attention
    // sections above it were left uncapped on the reasoning that they are
    // empty on a calm backend -- which is true of a calm backend and says
    // nothing about a busy one. At a 2020-session catalog they build 696
    // cards, four entities each, and afterhours walks all 2784 in the
    // layout and render passes of EVERY frame whether or not one of them
    // is on screen. That, and not the sidebar, is the whole of the idle
    // curve's slope (soak census, commit b39304b).
    //
    // The section HEADER still carries the true total ("Waiting on you
    // \xc2\xb7 333"), so a cap hides rows and never a number. The cap is the
    // one Recent already used, shared now so the four sections cannot
    // drift apart -- and it is provably a no-op on the twenty-session
    // fixture the suite renders, because twenty sessions cannot put
    // twenty-one rows in any one section.
    if (!waiting.empty()) {
        const bool folded = section_label(
            ctx, wrap, 1,
            "Waiting on you \xc2\xb7 " + std::to_string(waiting.size()),
            first, theme::status_blocked(), app, "waiting");
        first = false;
        // Actionable rows: emphasize the "waiting on you \xc2\xb7 8m" metadata.
        if (!folded)
            home_cards(ctx, wrap, app, waiting, kMaxSection, cardW, true,
                       true, 7100, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }
    if (!finished.empty()) {
        const bool folded = section_label(
            ctx, wrap, 900,
            "Finished since you looked \xc2\xb7 " +
                std::to_string(finished.size()),
            first, theme::tag_done_fg(), app, "finished");
        first = false;
        if (!folded)
            home_cards(ctx, wrap, app, finished, kMaxSection, cardW, false,
                       true, 7102, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }
    // Self-running work: a real section with real cards (title + relative
    // age), headed "SELF-RUNNING (N)" like the mock. Rendering the actual
    // running threads (not a lone caption) kills the old orphaned-caption
    // void (defect #14) — the count now sits ON a populated section.
    if (!selfRunning.empty()) {
        const bool folded = section_label(
            ctx, wrap, 1800,
            "Self-running \xc2\xb7 " + std::to_string(selfRunning.size()),
            first, theme::status_review(), app, "self_running");
        first = false;
        if (!folded)
            home_cards(ctx, wrap, app, selfRunning, kMaxSection, cardW,
                       false, true, 7104, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }

    if (!anyAttention && recent.empty()) {
        list_extent(260.0f);
        if (board_ui::empty_state(
                ctx, wrap, 800, cardW, 260.0f, "check",
                "You're all caught up",
                "Nothing needs you and there's no recent work to revisit. "
                "Start a conversation when the next piece of work is ready.",
                "home_empty", "New conversation"))
            app.requestNewThread = true;
    } else if (!anyAttention) {
        list_extent(2.0f + 30.0f + 6.0f);
        div(ctx, mk(wrap, 800),
            preset::EmptyStateText("You're all caught up.")
                .with_size(ComponentSize{percent(1.0f), pixels(30)})
                .with_margin(Margin{.top = pixels(2), .right = pixels(0),
                                    .bottom = pixels(6), .left = pixels(2)})
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("home_caught_up"));
    }
    if (!recent.empty()) {
        const bool folded = section_label(ctx, wrap, 2600, "Recent", first,
                                          theme::text_faint(), app,
                                          "recent");
        constexpr size_t kMaxRecent = kMaxSection;
        if (!folded)
            home_cards(ctx, wrap, app, recent, kMaxRecent, cardW, false,
                       false, 7106, shown, homeViewH, homeOffsetY,
                       homeTargetY);
    }
    hanabi::test_hooks::card_audit_counts() = {
        shown, homeMatched_,
        homeFirstBuilt_ < 0 ? 0 : homeFirstBuilt_};
    scroll_cursor_into_view(scroll.ent(), listH);
}

bool MainPaneSystem::section_label(UIContext<InputAction>& ctx, Entity& parent,
                          int id, const std::string& text, bool first,
                          theme::Color glyphColor, AppComponent& app,
                          const std::string& shelfKey) {
    const bool collapsed = app.collapsedShelves.count(shelfKey) != 0;
    list_extent((first ? theme::chrome::SPACE_2 : theme::chrome::SPACE_6) +
                hanabi::control::kComfortableHitTarget + theme::chrome::SPACE_2);

    auto row = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{
                percent(1.0f), pixels(hanabi::control::kComfortableHitTarget)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_margin(Margin{.top = pixels(first ? theme::chrome::SPACE_2
                                                       : theme::chrome::SPACE_6),
                                .right = pixels(0),
                                .bottom = pixels(theme::chrome::SPACE_2),
                                .left = pixels(0)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(0.3f)
            .with_debug_name("home_section"));

    row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (row.ent().get<afterhours::ui::HasClickListener>().down) {
        if (collapsed) app.collapsedShelves.erase(shelfKey);
        else app.collapsedShelves.insert(shelfKey);
        Settings::get().set_shelf_collapsed(shelfKey, !collapsed);
    }
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(14), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([collapsed, glyphColor](RectangleType r) {
                hanabi::glyph::chevron(r, collapsed, glyphColor, 3.2f);
            })
            .with_debug_name("home_section_chev"));

    // Content-sized, not percent(1.0): the chevron takes 14px off the row
    // and afterhours has no flex-grow (gap #18), so a full-width label
    // overflows its parent and floods the log with wrap/overflow warnings
    // — which also costs a solve_violations pass every frame. The row
    // itself still spans the pane, so the hover band does too.
    div(ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_label(upper(text))
            .with_size(ComponentSize{children(), pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::LABEL)
            .with_letter_spacing(1.0f)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("home_section_text"));

    return collapsed;
}

float MainPaneSystem::sub_agent_panel(UIContext<InputAction>& ctx, Entity& col,
                      AppComponent& app, const Pane& pane, float colWidth) {
    const auto& subs = pane.openSession->sub_agents;
    if (subs.empty()) return 0.0f;

    const size_t count = subs.size();
    int done = 0, blocked = 0;
    for (const auto& sa : subs) {
        if (sa.state == api::SubAgentState::Done) ++done;
        if (sa.state == api::SubAgentState::Blocked ||
            sa.state == api::SubAgentState::Failed)
            ++blocked;
    }
    std::string verdict = blocked ? "blocked"
                          : (done == static_cast<int>(count) ? "done"
                                                             : "running");
    const std::string key = rollup_key(app, pane);
    const bool open = app.expandedPiles.count(key) != 0;

    constexpr float kRowH = kSubAgentRowH;
    constexpr float kMargin = kSubAgentMargin;
    const float total = sub_agent_panel_height(app, pane);

    auto wrap = div(ctx, mk(col, 8000),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kMargin),
                                .bottom = pixels(kMargin)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("subrollup"));

    auto head = div(ctx, mk(wrap.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{children(), pixels(kRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(4)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(0.3f)
            .with_debug_name("subrollup_head"));
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (head.ent().get<afterhours::ui::HasClickListener>().down) {
        if (open) app.expandedPiles.erase(key);
        else app.expandedPiles.insert(key);
    }
    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(14), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([open](RectangleType r) {
                hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
            })
            .with_debug_name("subrollup_chev"));
    div(ctx, mk(head.ent(), 2),
        ComponentConfig{}
            .with_label(hanabi::text::fit_to_width(
                std::to_string(count) +
                    (count == 1 ? " sub-agent  \xc2\xb7  "
                                : " sub-agents  \xc2\xb7  ") +
                    verdict,
                colWidth - kSubRollupHeadChrome,
                [](const char* s) {
                    return theme::text_px(s, theme::type::MD);
                }))
            .with_size(ComponentSize{children(), pixels(18)})
            .with_margin(Margin{.left = pixels(4)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::MD)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("subrollup_label"));

    if (open) {
        auto chips = div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::Wrap)
                // The 16px indent is PADDING, not a left margin. A
                // percent()-sized child resolves against its parent's
                // content box and its own margin is never subtracted from
                // that (autolayout.h, Dim::Percent: "margins are external
                // spacing and not included in computed"), so `percent(1)`
                // plus `margin.left = 16` is a row exactly as wide as the
                // parent, shifted 16px right -- 16px of chips outside the
                // rollup, and the last chip on a line wrapping 16px late.
                // Padding indents the CHILDREN and leaves the row the size
                // the parent gave it, which is the same indent and the
                // right box. (Padding is inert on a label-only element,
                // gap #85 -- these are child divs, so it applies.)
                .with_margin(Margin{.top = pixels(6)})
                .with_padding(Padding{.left = pixels(16)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("subrollup_chips"));
        int i = 0;
        int hidden = 0;
        for (const auto& sa : subs) {
            if (!sub_agent_listed(sa)) {
                ++hidden;
                continue;
            }
            sub_chip(ctx, chips.ent(), 10 + i, sub_glyph_for(sa.state),
                     sa.title);
            ++i;
        }
        // What was left out, said out loud. A list that quietly omits rows
        // is a list you cannot trust; this is also the way back — the
        // control it names is one global setting, not a per-thread one.
        if (hidden > 0)
            sub_chip(ctx, chips.ent(), 10 + i, SubGlyph::Done,
                     std::to_string(hidden) + " finished hidden");
    }
    return total;
}

std::vector<hanabi::minimap::Slot> MainPaneSystem::sample_minimap_slots(
    const model::TranscriptLedger& led,
    const std::vector<api::Message>& msgs, float leadH, float totalH,
    float railH, std::string_view hiddenMarks, std::size_t& rowsVisited) {
    std::vector<hanabi::minimap::Slot> out;
    const std::size_t n = led.rows();
    if (n == 0 || totalH <= 0.0f || railH <= 0.0f) return out;
    const std::size_t cap =
        static_cast<std::size_t>(railH / hanabi::minimap::kMinDotH) + 2;
    const float ledgerH = led.total();
    if (n <= cap) {
        // One mark per visible row, exact, bounded by the rail.
        out.reserve(n);
        for (std::size_t r = 0; r < n; ++r) {
            const model::RowGeom& g = led.geom(r);
            ++rowsVisited;
            if (g.hidden || g.total() <= 0.0f) continue;
            const auto mark = row_mark(g, msgs[r], static_cast<int>(r));
            if (hanabi::minimap::mark_hidden(hiddenMarks, mark)) continue;
            out.push_back(hanabi::minimap::Slot{static_cast<int>(r),
                                                leadH + led.top_of(r),
                                                g.total(), mark});
        }
        return out;
    }
    constexpr std::size_t kProbes = 6;
    out.reserve(cap);
    const float slice = ledgerH / static_cast<float>(cap);
    for (std::size_t k = 0; k < cap; ++k) {
        const float y0 = slice * static_cast<float>(k);
        const float y1 = (k + 1 == cap) ? ledgerH : y0 + slice;
        const std::size_t r0 = led.visible_row_at(y0);
        const std::size_t r1 = led.visible_row_at(std::max(y0, y1 - 0.01f));
        int bestPri = 1 << 20;
        hanabi::minimap::Mark best = hanabi::minimap::Mark::Note;
        bool any = false;
        const std::size_t span = r1 >= r0 ? r1 - r0 + 1 : 1;
        const std::size_t step = std::max<std::size_t>(1, span / kProbes);
        for (std::size_t r = r0; r <= r1 && r < n; r += step) {
            const model::RowGeom& g = led.geom(r);
            ++rowsVisited;
            if (g.hidden) continue;
            const auto mark = row_mark(g, msgs[r], static_cast<int>(r));
            if (hanabi::minimap::mark_hidden(hiddenMarks, mark)) continue;
            const int pri = hanabi::minimap::mark_priority(mark);
            if (!any || pri < bestPri) {
                bestPri = pri;
                best = mark;
                any = true;
            }
        }
        if (!any) continue;
        out.push_back(hanabi::minimap::Slot{static_cast<int>(r0), leadH + y0,
                                            y1 - y0, best});
    }
    return out;
}

void MainPaneSystem::minimap_rail(UIContext<InputAction>& ctx, Entity& parent,
                  Entity& scrollEnt, const model::TranscriptLedger& led,
                  const std::vector<api::Message>& msgs, float leadH,
                  float paneW, float railTopY, float listH, float totalH,
                  float viewH, float scrollY, bool& follow,
                  hanabi::minimap::DragState& drag, model::PaneState& state,
                  bool itemsChanged, bool shown) {
    // A gesture outlives the frame that started it; a rail does not. When
    // the rail stops being drawn under a held button — the thread shrank,
    // the reader switched tabs, the pane got narrow — the state has to go
    // with it, or the next press inherits a drag nobody started.
    // `shown` is the caller's one predicate, already used to reserve this
    // lane in the reading band; asking again here with this frame's total
    // is how the two came to disagree.
    if (!shown || led.rows() == 0 ||
        !scrollEnt.has<afterhours::ui::HasScrollView>()) {
        drag = {};
        return;
    }
    const float railH = listH - 12.0f;
    const float railX = hanabi::minimap::rail_x(paneW);
    const float railY = railTopY + 6.0f;

    auto rail = div(ctx, mk(parent, 7400),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(hanabi::minimap::kRailW),
                                     pixels(railH)})
            .with_absolute_position()
            .with_translate(railX, railY)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(8)
            .with_debug_name("minimap_rail"));

    // ---- press, drag, release --------------------------------------
    // The whole gesture is arithmetic on ONE rectangle and the pointer.
    //
    // The rectangle is the rail's LAID-OUT rect, read back off the entity,
    // and not the railX/railY above. Those are what the config was given,
    // and a config's translate is in the PARENT's space while the pointer
    // is in the window's: hit-testing the pointer against them is off by
    // the pane's origin — 280px here — and reads as a gesture that simply
    // never starts (afterhours_gaps.md #286). The rect is one frame old,
    // which for a rail that has not moved is the same rect.
    const auto railRect = rail.ent().get<afterhours::ui::UIComponent>().rect();
    auto& sv = scrollEnt.get<afterhours::ui::HasScrollView>();
    const bool onRail = ctx.mouse.pos.x >= railRect.x &&
                        ctx.mouse.pos.x <= railRect.x + railRect.width &&
                        ctx.mouse.pos.y >= railRect.y &&
                        ctx.mouse.pos.y <= railRect.y + railRect.height;
    // Where the press LANDED decides whether this button-hold is ours.
    // Asked once, on the press frame, because the cursor leaves the rail
    // constantly during a real drag and the answer must not change when it
    // does.
    if (ctx.mouse.just_pressed) drag.armed = onRail;
    // Release ENDS it, wherever the pointer is — off the rail, over the
    // composer, outside the window. The gesture belongs to the button, not
    // to the rectangle it started in, so this is a plain "the button is
    // up" test and not a hit test that a cursor 400px away would fail.
    if (!ctx.mouse.left_down) drag = {};
    if (drag.armed && !drag.live && ctx.mouse.press_moved) {
        // afterhours' own 6px threshold (MousePointerState::
        // press_drag_threshold_px), which is also the one that withholds a
        // widget's click — so a press is a click or a drag and never both
        // halves of one, and the two answers cannot disagree.
        drag.live = true;
        drag.anchorY = ctx.mouse.pos.y;
        drag.anchorOffset = sv.scroll_offset.y;
    }
    if (drag.live) {
        // Clamped to the real extent, not through clamp_scroll: that
        // one still holds last frame's content size.
        const float want = std::min(
            hanabi::minimap::scrub_offset(drag.anchorOffset,
                                          ctx.mouse.pos.y - drag.anchorY,
                                          railH, viewH, totalH),
            std::max(0.0f, totalH - viewH));
        sv.scroll_offset.y = want;
        hanabi::set_scroll_target_y(sv, want);
        // Scrubbing is leaving the bottom, exactly as clicking a mark or
        // scrolling up by hand is: without this the follow-latch drags the
        // view back to the newest message between frames and the drag
        // fights it.
        follow = false;
        // Draw the band from THIS frame's offset rather than the one read
        // before the transcript was built, so it sits under the cursor on
        // the frame the cursor moved and not the frame after. The content
        // still lands a frame late (the virtualizer reads last frame's
        // scroll), which is what every wheel scroll here already does.
        scrollY = sv.scroll_offset.y;
    }

    const bool hot = drag.live || onRail;
    const bool rebuildSlots = itemsChanged || !state.minimapSlots ||
                              state.minimapTotalH != totalH ||
                              state.minimapRailH != railH ||
                              state.minimapLeadH != leadH;
    if (rebuildSlots) {
        std::size_t visited = 0;
        state.minimapSlots =
            std::make_shared<const std::vector<hanabi::minimap::Slot>>(
                sample_minimap_slots(led, msgs, leadH, totalH, railH,
                                     Settings::get().get_minimap_hidden_marks(),
                                     visited));
        hanabi::prof::tick("minimap.slot_rebuild");
        hanabi::prof::tick("minimap.rows_visited", visited);
        hanabi::prof::gauge("minimap.frame_probes_max", visited);
        state.minimapTotalH = totalH;
        state.minimapRailH = railH;
        state.minimapLeadH = leadH;
    } else {
        hanabi::prof::tick("minimap.slot_cache_hit");
    }
    const auto slots = state.minimapSlots;
    hanabi::prof::gauge("minimap.items", led.rows());
    hanabi::prof::gauge("minimap.marks", slots->size());

    const float hitW = std::max(hanabi::minimap::kRailW,
                                hanabi::control::kComfortableHitTarget);
    const float markOffset = hanabi::minimap::mark_hit_offset(hitW);
    auto marks = button(ctx, mk(rail.ent(), 901),
        ComponentConfig{}

            .with_size(ComponentSize{
                pixels(hitW),
                pixels(railH)})
            .with_absolute_position()
            .with_translate(markOffset, 0.0f)
            .with_transparent_bg()
            .with_custom_hover_bg(afterhours::Color{0, 0, 0, 0})
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.0f)
            .with_skip_tabbing(true)
            .with_on_draw_fg([slots, totalH, hot,
                              markOffset](RectangleType r) {
                for (const auto& slot : *slots) {
                    const float h = hanabi::minimap::slot_h(
                        slot.height, totalH, r.height);
                    if (h <= 0.0f) continue;
                    const float y = r.y + hanabi::minimap::slot_h(
                                              slot.topY, totalH, r.height);
                    hanabi::minimap::draw_mark(
                        RectangleType{r.x - markOffset, y,
                                      hanabi::minimap::kRailW, h},
                        slot.mark, hot);
                }
            })
            .with_debug_name("minimap_marks"));
    if (marks && !slots->empty() && railRect.height > 0.0f) {
        const float ratio = std::clamp(
            (ctx.mouse.pos.y - railRect.y) / railRect.height, 0.0f, 1.0f);
        const float contentY = ratio * totalH;
        // The first slot starts under the rollup's share of the total,
        // so the rail's first point or so lands before it. Clamp to
        // that slot rather than doing nothing: clicking the very top
        // of the rail means the top of the thread.
        const hanabi::minimap::Slot* selected = &slots->front();
        for (const auto& slot : *slots) {
            if (slot.topY > contentY) break;
            selected = &slot;
        }
        const float want = std::clamp(selected->topY - 12.0f, 0.0f,
                                      std::max(0.0f, totalH - viewH));
        sv.scroll_offset.y = want;
        hanabi::set_scroll_target_y(sv, want);
        follow = false;
    }

    // Where the viewport is, drawn LAST: the render buffer takes a
    // parent's own foreground before its children, so a scrubber painted
    // by the rail itself would sit under every mark.
    div(ctx, mk(rail.ent(), 950),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(hanabi::minimap::kRailW),
                                     pixels(railH)})
            .with_absolute_position()
            .with_translate(0.0f, 0.0f)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([scrollY, viewH, totalH](RectangleType r) {
                hanabi::minimap::draw_scrubber(r, scrollY, viewH, totalH);
            })
            .with_debug_name("minimap_scrubber"));
}

void MainPaneSystem::render_chat_welcome(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, float paneW, float paneH,
                         int paneIndex) {
    const float composerH =
        paneIndex >= 0 && paneIndex < static_cast<int>(composerHeights_.size())
            ? composerHeights_[static_cast<std::size_t>(paneIndex)]
            : 144.0f;
    const NewChatForm form = new_chat_form(paneW, paneH, composerH);
    auto page = div(ctx, mk(parent, 90),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("chat_welcome"));
    const api::spaces::Space* chosen = nullptr;
    for (const auto& sp : app.spaces)
        if (sp.id == app.newThreadSpaceId) chosen = &sp;
    const std::string spaceName = chosen ? chosen->name : "Personal";
    const float nameW = std::min(
        form.w - 90.0f,
        theme::text_px(spaceName, theme::type::chrome_points(16.0f),
                       theme::type::EMPHASIS) + 24.0f);
    const float pillW = 14.0f + 22.0f + 8.0f + std::max(30.0f, nameW) +
                        6.0f + 10.0f + 12.0f;
    const float pillX = (paneW - pillW) * 0.5f;
    const theme::Color pillGround = theme::header();
    auto pill = button(ctx, mk(page.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(pillW), pixels(38)})
            .with_absolute_position()
            .with_translate(pillX, form.top)
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(14), .right = pixels(12)})
            .with_custom_background(pillGround)
            .with_custom_hover_bg(theme::hover_over(pillGround))
            .with_border(theme::over_opacity(theme::roles().tab_ink,
                                             pillGround, 0.12),
                         pixels(1.0f))
            .with_corner_radius(19.0f)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_debug_name("new_chat_space_pill"));
    hanabi::a11y::set_name(pill.ent(), "Space: " + spaceName);
    const std::string emblem =
        chosen && !chosen->emoji.empty()
            ? chosen->emoji
            : spaceName.substr(0, 1);
    div(ctx, mk(pill.ent(), 1),
        ComponentConfig{}
            .with_label(emblem)
            .with_size(ComponentSize{pixels(22), pixels(22)})
            .with_custom_background(
                chosen && chosen->emoji.empty() ? theme::accent()
                : chosen                        ? theme::Color{0, 0, 0, 0}
                                                : theme::text_secondary())
            .with_custom_text_color(theme::Color{255, 255, 255, 255})
            .with_font_size(theme::type::chrome_points(
                chosen && !chosen->emoji.empty() ? 15.0f : 12.0f))
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_corner_radius(6.0f)
            .with_debug_name("new_chat_space_emblem"));
    div(ctx, mk(pill.ent(), 2),
        ComponentConfig{}
            .with_label(spaceName)
            .with_size(ComponentSize{pixels(std::max(30.0f, nameW)), pixels(22)})
            .with_margin(Margin{.left = pixels(8)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::chrome_points(16.0f))
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("new_chat_space_name"));
    const bool pickerOpen = app.newChatSpacePickerOpen &&
                            app.newChatSpacePickerPane == paneIndex;
    div(ctx, mk(pill.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(16), pixels(22)})
            .with_margin(Margin{.left = pixels(6)})
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([pickerOpen](RectangleType r) {
                const float cx = r.x + r.width * 0.5f;
                const float cy = r.y + r.height * 0.5f;
                const float d = pickerOpen ? -3.0f : 3.0f;
                afterhours::draw_line_ex({cx - 5.0f, cy - d}, {cx, cy + d},
                                         1.6f, theme::text_secondary());
                afterhours::draw_line_ex({cx, cy + d}, {cx + 5.0f, cy - d},
                                         1.6f, theme::text_secondary());
            })
            .with_debug_name("new_chat_space_chevron"));
    if (pill) {
        app.newChatSpacePickerOpen = !pickerOpen;
        app.newChatSpacePickerPane = paneIndex;
        if (app.newChatSpacePickerOpen) app.newChatSpaceQuery.clear();
    }
    if (form.sharing) {
        const std::string sharing =
            chosen ? "Shared with members" : "Only you";
        const float sharingW =
            theme::text_px(sharing, theme::type::chrome_points(12.0f),
                           theme::type::EMPHASIS) + 30.0f;
        auto line = div(ctx, mk(page.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(sharingW), pixels(16)})
                .with_absolute_position()
                .with_translate((paneW - sharingW) * 0.5f, form.top + 50.0f)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("new_chat_sharing"));
        div(ctx, mk(line.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(12), pixels(12)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([chosen](RectangleType r) {
                    const theme::Color ink = theme::text_secondary();
                    if (chosen) {
                        afterhours::draw_circle_v({r.x + 4.0f, r.y + 4.0f}, 2.4f, ink);
                        afterhours::draw_circle_v({r.x + 9.0f, r.y + 4.0f}, 2.4f, ink);
                        afterhours::draw_rectangle({r.x + 1.0f, r.y + 8.0f, 11.0f, 3.0f}, ink);
                    } else {
                        afterhours::draw_rectangle_lines_ex(
                            {r.x + 3.0f, r.y + 1.0f, 6.0f, 6.0f}, 1.2f, ink);
                        afterhours::draw_rectangle({r.x + 2.0f, r.y + 6.0f, 8.0f, 6.0f}, ink);
                    }
                })
                .with_debug_name("new_chat_sharing_icon"));
        div(ctx, mk(line.ent(), 2),
            ComponentConfig{}
                .with_label(sharing)
                .with_size(ComponentSize{pixels(sharingW - 18.0f), pixels(16)})
                .with_margin(Margin{.left = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::chrome_points(12.0f))
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("new_chat_sharing_text"));
    }
    // The name card: a radius-10 header card holding the field well,
    // at exactly the column's width. Empty keeps automatic naming.
    auto nameCard = div(ctx, mk(page.ent(), 5),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(form.w), pixels(kNewChatNameH)})
            .with_absolute_position()
            .with_translate(form.x, form.name_y)
            .with_padding(Padding{.top = pixels(10), .right = pixels(12),
                                  .bottom = pixels(18), .left = pixels(12)})
            .with_custom_background(theme::header())
            .with_border(theme::over_opacity(theme::resolved().text_secondary,
                                             theme::header(), 0.25),
                         pixels(1.0f))
            .with_corner_radius(10.0f)
            .with_debug_name("new_chat_name_card"));
    hanabi::ui::edged_text_input(
        ctx, mk(nameCard.ent(), 1), app.newThreadName,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(std::max(0.0f, form.w - 24.0f)),
                                     pixels(32)})
            .with_padding(Padding{.top = pixels(6), .right = pixels(8),
                                  .bottom = pixels(6), .left = pixels(8)})
            .with_custom_background(theme::canvas())
            .with_border(theme::over_opacity(theme::resolved().text_secondary,
                                             theme::canvas(), 0.25),
                         pixels(1.0f))
            .with_corner_radius(6.0f),
        "new_thread_name",
        theme::type::chrome_points(theme::type::HEADING_PT) *
            static_cast<float>(text_zoom()),
        "Thread name (optional)");
    if (form.hints) {
        const std::string sendCap =
            Settings::get().get_send_key() == hanabi::kSendKeyCmdReturn
                ? "\xe2\x8c\x98\xe2\x86\xa9"
                : "\xe2\x86\xa9";
        const std::vector<std::pair<std::string, std::string>> hints{
            {"/", "commands"}, {"@", "people and agents"}, {sendCap, "send"}};
        float hintsW = 0.0f;
        for (const auto& [cap, word] : hints)
            hintsW += std::max(22.0f, theme::text_px_mono(
                                          cap, theme::type::code_chrome_points(12.0f)) + 10.0f) +
                      5.0f + theme::text_px(word, theme::type::CHROME_BODY) + 22.0f;
        hintsW -= 14.0f;
        auto row = div(ctx, mk(page.ent(), 6),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(hintsW), pixels(20)})
                .with_absolute_position()
                .with_translate((paneW - hintsW) * 0.5f, form.hints_y)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("new_chat_hints"));
        int id = 1;
        for (const auto& [cap, word] : hints) {
            const float capW = std::max(
                22.0f, theme::text_px_mono(cap, theme::type::code_chrome_points(12.0f)) + 10.0f);
            div(ctx, mk(row.ent(), id),
                ComponentConfig{}
                    .with_label(cap)
                    .with_size(ComponentSize{pixels(capW), pixels(20)})
                    .with_margin(Margin{.left = pixels(id == 1 ? 0.0f : 14.0f)})
                    .with_custom_background(theme::keycap_fill_on(
                        theme::canvas(), theme::resolved().text_secondary))
                    .with_border(theme::keycap_border_on(
                                     theme::canvas(), theme::resolved().text_secondary),
                                 pixels(1.0f))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font("mono", theme::type::code_chrome_points(12.0f))
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_corner_radius(4.0f)
                    .with_debug_name("new_chat_hint_cap"));
            div(ctx, mk(row.ent(), id + 10),
                ComponentConfig{}
                    .with_label(word)
                    .with_size(ComponentSize{
                        pixels(theme::text_px(word, theme::type::CHROME_BODY) + 8.0f),
                        pixels(20)})
                    .with_margin(Margin{.left = pixels(5)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("new_chat_hint"));
            ++id;
        }
    }
    if (!pickerOpen) return;
    // The searchable Space panel, over everything below the pill.
    std::string query = app.newChatSpaceQuery;
    std::transform(query.begin(), query.end(), query.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    std::vector<const api::spaces::Space*> shown;
    for (const auto& sp : app.spaces) {
        std::string name = sp.name;
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (query.empty() || name.find(query) != std::string::npos)
            shown.push_back(&sp);
        if (shown.size() >= 8) break;
    }
    const float panelW = std::min(form.w, 360.0f);
    const float panelH = 46.0f + 34.0f * (shown.size() + 1) + 8.0f;
    auto panel = div(ctx, mk(page.ent(), 20),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(panelW), pixels(panelH)})
            .with_absolute_position()
            .with_translate((paneW - panelW) * 0.5f, form.top + 44.0f)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(6), .right = pixels(6),
                                  .bottom = pixels(6), .left = pixels(6)})
            .with_custom_background(theme::surface())
            .with_border(theme::hairline_on(theme::surface()), pixels(1.0f))
            .with_corner_radius(12.0f)
            .with_render_layer(12)
            .with_debug_name("new_chat_space_picker"));
    hanabi::ui::edged_text_input(
        ctx, mk(panel.ent(), 1), app.newChatSpaceQuery,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(panelW - 12.0f), pixels(34)})
            .with_margin(Margin{.bottom = pixels(6)})
            .with_custom_background(theme::canvas())
            .with_border(theme::border(), pixels(1.0f))
            .with_corner_radius(8.0f)
            .with_render_layer(13),
        "new_chat_space_search", theme::type::CHROME_BODY, "Search Spaces");
    const auto pick = [&](int id, const std::string& label,
                          const std::string& spaceId, const std::string& dbg) {
        const bool selected = (spaceId.empty() && !chosen) ||
                              (chosen && chosen->id == spaceId);
        auto row = button(ctx, mk(panel.ent(), id),
            hanabi::surface::option_row(panelW - 12.0f, 34.0f, selected, 13,
                                        theme::surface())
                .with_label((selected ? "\xe2\x9c\x93  " : "    ") + label)
                .with_padding(Padding{.left = pixels(10), .right = pixels(10)})
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name(dbg));
        if (row) {
            app.newThreadSpaceId = spaceId;
            app.newChatSpacePickerOpen = false;
            app.refocusComposer = true;
        }
    };
    pick(2, "Personal", "", "new_chat_space_personal");
    int id = 3;
    for (const auto* sp : shown)
        pick(id++, sp->name, sp->id, "new_chat_space_" + sp->id);
}

void MainPaneSystem::shell_card(UIContext<InputAction>& ctx, Entity& uiRoot, int id,
                RectangleType card, float stripH, bool mini,
                bool settings, const std::string& selected) {
    // A pane draws the field in its own palette. The geometry and
    // the clock stay the window's, so a light conversation in a dark
    // window shows the same lamp in light colours rather than the
    // dark lamp under an 88% canvas wash -- that wash was the grey,
    // nearly flat body the owner was looking at. Settings is chrome
    // furniture and takes the chrome palette, whatever thread its
    // pane came from. An empty mini cell draws no field at all: the
    // stage stands behind its card.
    shell::FieldPalette palette = shell::chrome_palette();
    if (!settings && !selected.empty()) {
        const theme::PaneScope scope = pane_theme_scope(selected);
        palette = shell::active_palette();
    }
    theme::Color settingsGround = theme::color::to_color(
        theme::chrome_tokens().resolved.roles.canvas);
    settingsGround.a = static_cast<unsigned char>(std::lround(
        theme::chrome_tokens().resolved.grounds.settings * 255.0));
    const bool field = !(mini && model::is_empty_cell(selected));
    div(ctx, mk(uiRoot, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(card.width), pixels(card.height)})
            .with_absolute_position()
            .with_translate(card.x, card.y)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(0)
            .with_on_draw_bg([card, stripH, mini, settings, palette,
                              settingsGround, field](RectangleType) {
                if (!mini)
                    shell::draw_shadow(card, theme::radius::kWindowFrame,
                                       theme::shadow::kWindowCard);
                const RectangleType body{card.x, card.y + stripH, card.width,
                                         std::max(0.0f, card.height - stripH)};
                if (field) shell::draw_field(body, palette);
                if (settings && shell::backdrop_on())
                    afterhours::draw_rectangle(body, settingsGround);
            })
            .with_debug_name("shell_card_" + std::to_string(id)));
}

void MainPaneSystem::render_shell(UIContext<InputAction>& ctx, Entity& uiRoot,
                  AppComponent& app, int settingsPane) {
    const auto* layout = find_singleton<LayoutComponent>();
    if (layout == nullptr) return;
    app.companionHost.valid = false;
    // The strip builds after this system and notes where each selected
    // tab joins its pane (shell_chrome.h); last frame's joins go now.
    shell::clear_tab_joins();
    const float outerStrip = layout->tabStripHeight;
    const float miniStrip = shell::strip_height(true);
    // Stages first, so a mini window's shadow lands on its stage and
    // not under the card beside it.
    for (const model::ShellStage& st : shellFrame_.stages) {
        const RectangleType leaf{static_cast<float>(st.leaf.x), static_cast<float>(st.leaf.y),
                                 static_cast<float>(st.leaf.width), static_cast<float>(st.leaf.height)};
        const RectangleType stage{static_cast<float>(st.stage.x), static_cast<float>(st.stage.y),
                                  static_cast<float>(st.stage.width), static_cast<float>(st.stage.height)};
        const RectangleType mini{static_cast<float>(st.mini.x), static_cast<float>(st.mini.y),
                                 static_cast<float>(st.mini.width), static_cast<float>(st.mini.height)};
        div(ctx, mk(uiRoot, 2200 + st.pane),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(leaf.width), pixels(leaf.height)})
                .with_absolute_position()
                .with_translate(leaf.x, leaf.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(0)
                .with_on_draw_bg([leaf, stage, mini](RectangleType) {
                    shell::draw_shadow(leaf, theme::radius::kWindowFrame,
                                       theme::shadow::kWindowCard);
                    afterhours::draw_rectangle(stage, theme::chrome::stage());
                    shell::draw_shadow(mini, theme::radius::kMini,
                                       theme::shadow::kMiniWindow);
                    // No bed inside the mini window. Its cells draw
                    // their own fields and everything between them --
                    // gutters, seams, the frame -- is the solid stage.
                    afterhours::draw_rectangle(mini, theme::chrome::stage());
                })
                .with_debug_name("multiplex_stage_" + std::to_string(st.pane)));
    }
    for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
        const RectangleType card{static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                                 static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
        const float stripH = leaf.mini ? miniStrip : outerStrip;
        // The pane's own selection, which is what its transcript and
        // composer resolve from. The leaf's copy should agree, and a
        // card that disagrees paints one thread's field under
        // another thread's words.
        const std::string& shown =
            leaf.pane >= 0 && leaf.pane < static_cast<int>(app.panes.size())
                ? app.panes[static_cast<std::size_t>(leaf.pane)].selectedId
                : leaf.selected;
        if (!leaf.group_selected)
            shell_card(ctx, uiRoot, 2100 + leaf.pane, card, stripH, leaf.mini,
                       leaf.pane == settingsPane, shown);
    }
    for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
        if (leaf.group_selected) continue;
        const int i = leaf.pane;
        if (i < 0 || i >= static_cast<int>(app.panes.size())) continue;
        Pane& pane = app.panes[static_cast<std::size_t>(i)];
        const RectangleType card{static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                                 static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
        const float stripH = leaf.mini ? miniStrip : outerStrip;
        const float ownH = i < static_cast<int>(composerHeights_.size())
                               ? composerHeights_[static_cast<std::size_t>(i)]
                               : 0.0f;
        const bool newChat = ownH > 0.0f &&
                             app.composer_target_for(i).session_id.empty();
        const float bodyH = std::max(
            0.0f, card.height - stripH - (newChat ? 0.0f : ownH));
        // The focused conversation's Companion carves its own card: a
        // side pane takes width, the stage takes height above the
        // composer, and Full Focus leaves the conversation its 380.
        // Only the focused pane carves, because only one Companion is
        // drawn -- the others are records until their thread is.
        float transcriptW = card.width;
        float transcriptH = bodyH;
        if (i == app.clamp_pane(app.focusedPane) && pane.openSession &&
            i != settingsPane) {
            namespace cc = companion_container;
            if (cc::Record* r = companion_open::record(app, pane.openSession->summary.id);
                r != nullptr && r->open && r->posture != cc::Posture::Overlay) {
                const float top = card.y + stripH;
                if (r->posture == cc::Posture::Stage) {
                    const float stageH = std::clamp(
                        cc::stage_height(r->stage_detent, bodyH, 56.0f), 56.0f,
                        std::max(56.0f, bodyH - 120.0f));
                    transcriptH = bodyH - stageH;
                    // Under the composer, which the composer loop lifts
                    // onto the stage's top edge.
                    app.companionHost = {true, card.x, top + transcriptH + ownH, card.width,
                                         stageH, pane.openSession->summary.id, i};
                } else {
                    const float wanted = r->posture == cc::Posture::Focus
                                             ? std::max(cc::kPanelMinWidth,
                                                        card.width - cc::kFocusColumn)
                                             : r->width;
                    const float panelW = std::clamp(wanted, std::min(cc::kPanelMinWidth, card.width * 0.7f),
                                                    std::max(200.0f, card.width - 260.0f));
                    transcriptW = card.width - panelW;
                    app.companionHost = {true, card.x + transcriptW, top, panelW,
                                         card.height - stripH,
                                         pane.openSession->summary.id, i};
                }
            }
        }
        // Clicking anywhere in a pane focuses it, cells included.
        const auto* strip = find_singleton<TabStripComponent>();
        const bool menuOwnsPress = app.menuOpenAtFrameStart || app.rowMenuOpen ||
                                   (strip != nullptr && strip->menuOpen);
        if (ctx.mouse.just_pressed && app.focusedPane != i && !menuOwnsPress &&
            afterhours::ui::is_mouse_inside(ctx.mouse.pos, card)) {
            app.focusedPane = i;
            app.paneFocusPending = i;
        }
        auto col = div(ctx, mk(uiRoot, 2300 + i),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(transcriptW), pixels(transcriptH)})
                .with_absolute_position()
                .with_translate(card.x, card.y + stripH)
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(Overflow::Hidden)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(1)
                .with_debug_name(i == 0 && !leaf.mini ? std::string("main_content")
                                 : leaf.mini ? "mini_pane_" + std::to_string(i)
                                 : i == 1 ? std::string("split_right")
                                          : "split_pane_" + std::to_string(i)));
        if (model::is_empty_cell(pane.selectedId)) {
            render_empty_cell(ctx, col.ent(), app, i, card.width, bodyH);
        } else if (i == settingsPane) {
            app.settingsHostX = card.x;
            app.settingsHostY = card.y + stripH;
            app.settingsHostW = card.width;
            app.settingsHostH = bodyH;
        } else {
            // A page gets the body under its navigation row, inside the
            // card, so the divider gutters beside it stay grabbable and
            // the strip keeps its title and its close button.
            if (model::is_web_panel_tab(pane.selectedId) &&
                model::resolve_web_panel_tab(app.backendSettings, pane.selectedId)
                    .ready() &&
                transcriptW > 0.0f && transcriptH > model::kWebPanelNavH)
                app.webHosts.push_back({pane.selectedId, i, card.x,
                                        card.y + stripH + model::kWebPanelNavH,
                                        transcriptW,
                                        transcriptH - model::kWebPanelNavH});
            const PaneTextScope paneText(pane_factor(leaf.mini));
            render_transcript(ctx, col.ent(), app, pane, transcriptW, transcriptH);
        }
    }
    apply_pane_nudge(app);
    // Gutters, with their grab bars. One divider at every depth.
    for (std::size_t d = 0; d < shellFrame_.dividers.size(); ++d)
        shell_divider(ctx, uiRoot, app, shellFrame_.dividers[d], static_cast<int>(d));
    // Corners, then the focus ring over the cut.
    for (const model::ShellLeaf& leaf : shellFrame_.leaves) {
        if (leaf.mini) continue;
        const RectangleType card{static_cast<float>(leaf.rect.x), static_cast<float>(leaf.rect.y),
                                 static_cast<float>(leaf.rect.width), static_cast<float>(leaf.rect.height)};
        div(ctx, mk(uiRoot, 2700 + leaf.pane),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(card.width), pixels(card.height)})
                .with_absolute_position()
                .with_translate(card.x, card.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(7)
                .with_on_draw_fg([card](RectangleType) {
                    shell::cut_corners(card, theme::radius::kWindowFrame);
                })
                .with_debug_name("shell_corners_" + std::to_string(leaf.pane)));
    }
    for (const model::ShellStage& st : shellFrame_.stages) {
        const RectangleType mini{static_cast<float>(st.mini.x), static_cast<float>(st.mini.y),
                                 static_cast<float>(st.mini.width), static_cast<float>(st.mini.height)};
        const theme::Color stage = theme::chrome::stage();
        div(ctx, mk(uiRoot, 2750 + st.pane),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(mini.width), pixels(mini.height)})
                .with_absolute_position()
                .with_translate(mini.x, mini.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(7)
                .with_on_draw_fg([mini, stage](RectangleType) {
                    shell::cut_corners(mini, theme::radius::kMini, 0xf, &stage);
                })
                .with_debug_name("mini_corners_" + std::to_string(st.pane)));
    }
    if (const model::ShellLeaf* leaf = shellFrame_.leaf_for_pane(app.focusedPane);
        leaf != nullptr && !leaf->group_selected && Settings::get().get_pane_focus_ring()) {
        const RectangleType card{static_cast<float>(leaf->rect.x), static_cast<float>(leaf->rect.y),
                                 static_cast<float>(leaf->rect.width), static_cast<float>(leaf->rect.height)};
        const float radius = leaf->mini ? theme::radius::kTile : theme::radius::kWindowFrame;
        // This pane's own stripe, resolved while its scope is up. The
        // closure below runs after every scope ended, so reading the
        // theme there gave every pane the chrome palette's blue.
        const theme::Color ringInk = [&] {
            const theme::PaneScope own = pane_theme_scope(
                leaf->pane >= 0 &&
                        leaf->pane < static_cast<int>(app.panes.size())
                    ? app.panes[static_cast<std::size_t>(leaf->pane)]
                          .selectedId
                    : leaf->selected);
            return theme::color::to_color(theme::roles().stripe);
        }();
        div(ctx, mk(uiRoot, 2790),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(card.width), pixels(card.height)})
                .with_absolute_position()
                .with_translate(card.x, card.y)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_on_draw_fg([card, radius, outerStrip, miniStrip,
                                  ringInk, pane = leaf->pane,
                                  mini = leaf->mini,
                                  strength = hanabi::pane_ring_strength_ratio(
                                      Settings::get().get_pane_ring_strength())](
                                     RectangleType) {
                    // The ring frames the pane BODY, below the tab
                    // strip, and it draws for a single pane too: the
                    // reference always shows where the keyboard is.
                    // Its top edge leaves the selected tab's join out
                    // (shell_chrome.h), so the tab merges into the
                    // pane instead of being cut off from it by the
                    // very line that's supposed to show focus. The
                    // strip noted that join while building this
                    // frame, after this closure was queued and
                    // before it ran.
                    const float strip = mini ? miniStrip : outerStrip;
                    shell::draw_focus_ring(
                        RectangleType{card.x, card.y + strip, card.width,
                                      std::max(0.0f, card.height - strip)},
                        radius, strength,
                        shell::tab_join_for(pane, card.y + strip), ringInk);
                })
                .with_debug_name("pane_focus_ring"));
        // Which pane the ring is on, as a name a script can wait for.
        // The ring itself keeps one name wherever it stands, so a
        // latency arm couldn't tell a pane click's paint from the
        // frame before it and named the caret instead.
        div(ctx, mk(uiRoot, 2791),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(2), pixels(2)})
                .with_absolute_position()
                .with_translate(card.x, card.y)
                .with_ignore_pointer_events()
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("pane_focused_" +
                                 std::to_string(leaf->pane)));
    }
}

void MainPaneSystem::render_empty_cell(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, int paneIndex, float w, float h) {
    auto card = div(ctx, mk(parent, 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(std::max(0.0f, w - 20.0f)),
                                     pixels(std::max(0.0f, h - 20.0f))})
            .with_absolute_position()
            .with_translate(10.0f, 10.0f)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_bg([](RectangleType r) {
                theme::Color fill = theme::surface();
                fill.a = static_cast<unsigned char>(std::lround(0.45 * 255.0));
                shell::draw_rounded(r, 10.0f, fill);
                theme::Color ink = theme::text_secondary();
                ink.a = static_cast<unsigned char>(std::lround(0.35 * 255.0));
                // A [5,4] dash around the card.
                for (float x = r.x + 10.0f; x < r.x + r.width - 10.0f; x += 9.0f) {
                    afterhours::draw_rectangle(RectangleType{x, r.y, 5.0f, 1.0f}, ink);
                    afterhours::draw_rectangle(RectangleType{x, r.y + r.height - 1.0f, 5.0f, 1.0f}, ink);
                }
                for (float y = r.y + 10.0f; y < r.y + r.height - 10.0f; y += 9.0f) {
                    afterhours::draw_rectangle(RectangleType{r.x, y, 1.0f, 5.0f}, ink);
                    afterhours::draw_rectangle(RectangleType{r.x + r.width - 1.0f, y, 1.0f, 5.0f}, ink);
                }
            })
            .with_debug_name("empty_cell_" + std::to_string(paneIndex)));
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label("Nothing here yet")
            .with_size(ComponentSize{pixels(160), pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Center)
            .with_roundness(0.0f)
            .with_debug_name("empty_cell_label"));
    auto create = button(ctx, mk(card.ent(), 2),
        ComponentConfig{}
            .with_label("Create new chat")
            .with_size(ComponentSize{pixels(128), pixels(24)})
            .with_margin(Margin{.top = pixels(10)})
            .with_custom_background(theme::surface())
            .with_border(theme::hairline_on(theme::surface()), pixels(1.0f))
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_corner_radius(6.0f)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_debug_name("empty_cell_create"));
    if (create) {
        app.focusedPane = paneIndex;
        app.requestNewThread = true;
    }
}

void MainPaneSystem::apply_pane_nudge(AppComponent& app) {
    if (!app.requestPaneNudge) return;
    const auto nudge = *app.requestPaneNudge;
    app.requestPaneNudge.reset();
    const model::ShellLeaf* leaf = shellFrame_.leaf_for_pane(app.focusedPane);
    if (leaf == nullptr) return;
    const model::ShellDivider* chosen = nullptr;
    const model::ShellDivider* fallback = nullptr;
    for (const auto& d : shellFrame_.dividers) {
        if (d.row != nudge.row) continue;
        const double leafLo = d.row ? leaf->rect.x : leaf->rect.y;
        const double leafHi = leafLo + (d.row ? leaf->rect.width : leaf->rect.height);
        const double gutter = d.row ? d.gutter.x : d.gutter.y;
        const double otherLo = d.row ? leaf->rect.y : leaf->rect.x;
        const double otherHi = otherLo + (d.row ? leaf->rect.height : leaf->rect.width);
        const double gLo = d.row ? d.gutter.y : d.gutter.x;
        const double gHi = gLo + (d.row ? d.gutter.height : d.gutter.width);
        if (otherHi <= gLo + 1.0 || otherLo >= gHi - 1.0) continue;
        const bool after = std::abs(gutter - leafHi) < 9.0;
        const bool before = std::abs(gutter + model::kLayoutGutter - leafLo) < 9.0;
        if (!after && !before) continue;
        if ((nudge.points > 0) == after) chosen = &d;
        else fallback = &d;
    }
    const model::ShellDivider* d = chosen != nullptr ? chosen : fallback;
    if (d == nullptr || d->pair_extent <= 1.0 || d->pair_fraction <= 0.0) return;
    const double usable = (d->row ? d->split_rect.width : d->split_rect.height) -
                          model::kLayoutGutter;
    const double floor = std::min(std::max(0.1 * usable, model::kLayoutMinPane),
                                  d->pair_extent / 2.0);
    const double first = std::clamp(d->first_extent + nudge.points, floor,
                                    d->pair_extent - floor);
    if (model::layout_resize_split(app.layoutDocument, d->split, d->index,
                                   d->pair_fraction * first / d->pair_extent)) {
        if (const auto* window = app.layoutDocument.live_window()) {
            const auto panes = model::layout_panes(*window);
            app.paneShares.clear();
            for (const auto& pane : panes)
                app.paneShares.push_back(static_cast<float>(pane.share));
            if (panes.size() == 2)
                app.splitRatio = static_cast<float>(panes.front().share);
        }
    }
}

void MainPaneSystem::shell_divider(UIContext<InputAction>& ctx, Entity& uiRoot,
                   AppComponent& app, const model::ShellDivider& d, int which) {
    const RectangleType gutter{static_cast<float>(d.gutter.x), static_cast<float>(d.gutter.y),
                               static_cast<float>(d.gutter.width), static_cast<float>(d.gutter.height)};
    const bool dragging = app.splitDragging;
    auto widget = divider(ctx, mk(uiRoot, 2600 + which), d.row ? Axis::X : Axis::Y,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(gutter.width), pixels(gutter.height)})
            .with_absolute_position()
            .with_translate(gutter.x, gutter.y)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(6)
            .with_on_draw_fg([gutter, d, dragging](RectangleType) {
                shell::draw_grab(gutter, d.row, dragging);
            })
            .with_debug_name(which == 0 ? std::string("split_divider")
                                        : "split_divider_" + std::to_string(which + 1)));
    const bool down = widget.ent().template has<afterhours::ui::HasDragListener>() &&
                      widget.ent().template get<afterhours::ui::HasDragListener>().down;
    app.splitDragging = (which == 0 ? false : app.splitDragging) || down;
    if (!widget || d.pair_extent <= 1.0 || d.pair_fraction <= 0.0) return;
    // Neighbours only, floored at the larger of a tenth and 140 where
    // that fits. The document takes the fraction; the flat shares are
    // read back from it so nothing later adopts a stale row.
    const double usable = (d.row ? d.split_rect.width : d.split_rect.height) -
                          model::kLayoutGutter;
    const double floor = std::min(std::max(0.1 * usable, model::kLayoutMinPane),
                                  d.pair_extent / 2.0);
    const double first = std::clamp(d.first_extent + widget.template as<float>(),
                                    floor, d.pair_extent - floor);
    if (model::layout_resize_split(app.layoutDocument, d.split, d.index,
                                   d.pair_fraction * first / d.pair_extent)) {
        if (const auto* window = app.layoutDocument.live_window()) {
            const auto panes = model::layout_panes(*window);
            app.paneShares.clear();
            for (const auto& pane : panes)
                app.paneShares.push_back(static_cast<float>(pane.share));
            if (panes.size() == 2)
                app.splitRatio = static_cast<float>(panes.front().share);
        }
    }
}

void MainPaneSystem::pane_column(UIContext<InputAction>& ctx, Entity& parent,
                 AppComponent& app, int index, float w, float h) {
    Pane& pane = app.panes[static_cast<size_t>(index)];
    const bool focused = app.focusedPane == index;
    auto col = div(ctx, mk(parent, 10 + index),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(h)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(index == 0   ? std::string("split_left")
                             : index == 1 ? std::string("split_right")
                                          : "split_pane_" + std::to_string(index)));

    // Clicking anywhere in a pane focuses it. A press rather than a
    // release, and read BEFORE the pane builds, so the click that focuses
    // a pane also lands on whatever it was aimed at inside it.
    const auto* strip = find_singleton<TabStripComponent>();
    const bool menuOwnsPress = app.menuOpenAtFrameStart || app.rowMenuOpen ||
                               (strip != nullptr && strip->menuOpen);
    if (ctx.mouse.just_pressed && !focused && !menuOwnsPress &&
        afterhours::ui::is_mouse_inside(
            ctx.mouse.pos, pane_screen_rect(app, index))) {
        app.focusedPane = index;
        app.paneFocusPending = index;
    }

    if (model::is_settings_tab(pane.selectedId)) {
        // The surface fills this pane, exactly as it fills the window
        // when there is only one: settings_system.h reads the rect.
        const RectangleType pr = pane_screen_rect(app, pane_index(app, pane));
        app.settingsHostX = pr.x;
        app.settingsHostY = pr.y;
        app.settingsHostW = w;
        app.settingsHostH = h;
    } else {
        render_transcript(ctx, col.ent(), app, pane, w, h);
    }

    // Which pane the keyboard is in. A hairline down the pane's inside
    // edge rather than a full border: two boxed panes read as two windows,
    // and the reference has no boxes anywhere in the main pane.
    if (focused) focus_edge(ctx, col.ent(), h);
}

void MainPaneSystem::new_divider(UIContext<InputAction>& ctx, Entity& parent,
                        int id, int count, float rowW) {
    const std::string label =
        std::to_string(count) +
        (count == 1 ? " new message" : " new messages");
    // The label is a real text element, not something painted in
    // on_draw_fg: drawn text never reaches the visible-text registry, so a
    // divider drawn wholesale would be invisible to every assertion about
    // it. The rule is drawn, the words are a widget.
    constexpr float kGap = 10.0f;
    const float lw = std::min(
        std::max(12.0f, rowW - 2.0f),
        numeric_text::width(label, theme::type::CHROME_BODY_PT, true));

    auto row = div(ctx, mk(parent, 8600 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kNewDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexEnd)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("new_divider"));
    // The rule fills what the label leaves. afterhours has no flex-grow
    // (gap #18), so its width is computed rather than grown — and it is
    // sized off the COLUMN width the caller laid out, since percent() here
    // would resolve against the row and overflow it (gap #53).
    // Explicit width, NOT percent(1.0): a percent child in a NoWrap row
    // resolves against the whole row, so it would take all of it, push the
    // label out, and get silently shrunk to fit — the exact trap in gap
    // #53, which cost an hour here before the label reappeared.
    float ruleW = std::max(0.0f, rowW - lw - kGap - 2.0f);
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(ruleW), pixels(kNewDividerH)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([](RectangleType r) {
                const float cy = r.y + r.height * 0.5f;
                afterhours::draw_line_ex(
                    afterhours::vec2{r.x, cy},
                    afterhours::vec2{r.x + r.width, cy}, 1.0f,
                    theme::highlight());
            })
            .with_debug_name("new_divider_rule"));
    auto labelRow = div(
        ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(lw + 2.0f), pixels(kNewDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexEnd)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("new_divider_label"));
    numeric_row(ctx, labelRow.ent(), label, kNewDividerH,
                theme::highlight(), theme::type::CHROME_BODY_PT, true, lw);
}

void MainPaneSystem::date_divider(UIContext<InputAction>& ctx, Entity& parent,
                         int id, int64_t at, float rowW) {
    const std::string label = fmtutil::day_label(at);
    if (label.empty()) {
        // Unnameable day (a stamp the C library cannot convert). The row
        // still takes its measured height — the item list already counted
        // it, and a row that silently occupies nothing shifts every spacer
        // below it.
        div(ctx, mk(parent, 8700 + id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(kDateDividerH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("date_divider"));
        return;
    }
    constexpr float kGap = 12.0f;
    const float lw = std::min(
        std::max(12.0f, rowW - 2.0f * kGap),
        numeric_text::width(label, theme::type::CAPTION_PT, true));

    auto row = div(ctx, mk(parent, 8700 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kDateDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("date_divider"));
    // Explicit widths, never percent(1.0): a percent child in a NoWrap row
    // resolves against the whole row and shoves its siblings out (gap #53).
    // The label is centred, and each rule is capped so date metadata does
    // not visually divide the conversation as strongly as a run outcome.
    float ruleW = std::max(0.0f, std::min(72.0f,
                           (rowW - lw - 2.0f * kGap) * 0.5f));
    const auto rule = [&](int childId) {
        div(ctx, mk(row.ent(), childId),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(ruleW),
                                         pixels(kDateDividerH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    const float cy = r.y + r.height * 0.5f;
                    afterhours::draw_line_ex(
                        afterhours::vec2{r.x, cy},
                        afterhours::vec2{r.x + r.width, cy}, 1.0f,
                        transcript_rule());
                })
                .with_debug_name("date_divider_rule"));
    };
    rule(1);
    auto labelRow = div(
        ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(lw + 2.0f * kGap),
                                     pixels(kDateDividerH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("date_divider_label"));
    numeric_row(ctx, labelRow.ent(), label, kDateDividerH, stamp_ink(),
                theme::type::CAPTION_PT, true, lw);
    rule(3);
}

void MainPaneSystem::run_outcome_divider(UIContext<InputAction>& ctx, Entity& parent,
                                int id, const api::Message& m, float rowW) {
    const std::string outcome = outcome_label(m);
    const theme::Color ink = outcome_is_failure(m.run_outcome)
                                 ? theme::status_blocked()
                                 : stamp_ink();
    float lw = 30.0f;
    if (auto* fm = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::ui::FontManager>())
        lw = afterhours::measure_text(fm->get_active_font(),
                                      outcome.c_str(), caption_px(12.0f),
                                      1.0f)
                 .x;
    constexpr float kGap = 8.0f;  // the reference app's HStack(spacing: 8)

    auto row = div(ctx, mk(parent, 8800 + id),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kRunOutcomeH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_margin(Margin{.top = pixels(kRunOutcomeGapTop), .bottom = pixels(kRunOutcomeGapBot)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("run_outcome_divider"));
    // Explicit widths, never percent(1.0): a percent child in a NoWrap row
    // resolves against the whole ROW and shoves its siblings out (gap #53).
    // The word is centred, so each rule takes half of what it leaves.
    lw = std::min(lw, std::max(12.0f, rowW - 2.0f * kGap));
    float ruleW = std::max(0.0f, (rowW - lw - 2.0f * kGap) * 0.5f);
    const auto rule = [&](int childId) {
        div(ctx, mk(row.ent(), childId),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(ruleW),
                                         pixels(kRunOutcomeH)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    const float cy = r.y + r.height * 0.5f;
                    afterhours::draw_line_ex(
                        afterhours::vec2{r.x, cy},
                        afterhours::vec2{r.x + r.width, cy}, 1.0f,
                        transcript_rule());
                })
                .with_debug_name("run_outcome_rule"));
    };
    rule(1);
    div(ctx, mk(row.ent(), 2),
        haloed(ComponentConfig{}
            .with_label(outcome)
            .with_size(ComponentSize{pixels(lw + 2.0f * kGap),
                                     pixels(kRunOutcomeH)})
            .with_transparent_bg()
            .with_custom_text_color(ink)
            // Chrome body, not a caption. The reference's word measures
            // 63x12 for "interrupted"; at the 10pt caption step
            // Hanabi drew it 54x10, easy to miss between two rules
            // that do run the full column. Its ink stays the stamp:
            // the near-white the film shows is the backdrop treatment,
            // and metadata_ink already moves this ink there whenever
            // a backdrop is actually drawing.
            .with_font_size(caption_px(12.0f))
            .with_text_inset(0.0f, 0.0f)
            .with_alignment(TextAlignment::Center)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("run_outcome_label")));
    rule(3);
}

void MainPaneSystem::colour_links(InlineParse& ip,
                         const std::vector<hanabi::links::Link>& links) {
    if (links.empty() || ip.spans.empty()) return;
    hanabi::SmallVector<afterhours::ui::TextSpan, 8> out;
    hanabi::SmallVector<hanabi::md::RunStyle, 8> styles;
    size_t at = 0;  // byte offset of this span's start within ip.visible
    for (std::size_t i = 0; i < ip.spans.size(); ++i) {
        const auto& sp = ip.spans[i];
        const hanabi::md::RunStyle style =
            i < ip.styles.size() ? ip.styles[i] : hanabi::md::RunStyle{};
        if (sp.object) {
            out.push_back(sp);
            styles.push_back(style);
            at += sp.text.size();
            continue;
        }
        size_t cut = 0;  // how much of this span is already emitted
        for (const auto& l : links) {
            if (l.off + l.len <= at + cut || l.off >= at + sp.text.size())
                continue;
            const size_t b = l.off > at + cut ? l.off - at : cut;
            const size_t e = std::min(l.off + l.len - at, sp.text.size());
            if (b > cut) {
                out.push_back(afterhours::ui::TextSpan{
                    sp.text.substr(cut, b - cut), sp.color, sp.weight});
                styles.push_back(style);
            }
            const bool web = l.id.starts_with("http://") ||
                             l.id.starts_with("https://");
            out.push_back(afterhours::ui::TextSpan{
                sp.text.substr(b, e - b),
                web ? theme::message_link() : theme::link(), sp.weight});
            styles.push_back(style);
            cut = e;
        }
        if (cut < sp.text.size()) {
            out.push_back(afterhours::ui::TextSpan{sp.text.substr(cut),
                                                   sp.color, sp.weight});
            styles.push_back(style);
        }
        at += sp.text.size();
    }
    ip.spans = std::move(out);
    ip.styles = std::move(styles);
}

void MainPaneSystem::link_hotspot(UIContext<InputAction>& ctx, Entity& el,
                         const std::string& text,
                         const std::vector<hanabi::links::Link>& links,
                         float fontPx,
                         const hanabi::find_highlight::Leading& lead,
                         const ecs::LineDrawState* drawn) {
    if (links.empty() || !el.has<afterhours::ui::UIComponent>()) return;
    const RectangleType r = painted_rect(el);
    static const std::vector<afterhours::ui::TextSpan> kNoSpans;
    const std::string id = hanabi::links::hit(
        r, text, links, fontPx, ctx.mouse.pos.x, ctx.mouse.pos.y, lead,
        drawn ? drawn->spans : kNoSpans, drawn ? drawn->face : "",
        drawn ? drawn->line_h : 0.0f,
        drawn ? std::span<const hanabi::run_text::Run>(drawn->runs)
              : std::span<const hanabi::run_text::Run>{});
    if (id.empty()) return;
    if (AppComponent* app = app_singleton();
        app != nullptr && app->messageMenuOpen && !app->messageMenuNativeTried &&
        ctx.mouse.right_just_released && ctx.mouse_was_in_subtree(el.id)) {
        app->messageMenuLinkId = id;
        app->messageMenuLinkUrl = link_url(*app, id);
    }
    if (el.has<afterhours::ui::HasCursor>())
        el.get<afterhours::ui::HasCursor>().cursor =
            afterhours::ui::CursorType::Pointer;
    if (!ctx.mouse.just_pressed) return;
    AppComponent* app = app_singleton();
    if (app == nullptr) return;
    const std::string_view tp = hanabi::links::kThreadPrefix;
    // An item opens beside its conversation, in a tab of that
    // conversation's Companion. "Open items in" governs the destination,
    // a stored "Open diffs in Hanabi" off and tasks-out-of-the-Companion
    // still win for their own kind, and Cmd-click (Ctrl in scripts) always
    // means the browser. A browser answer falls through to the tracker
    // url below, which is the fallback a diff has always taken.
    const char entityKind =
        id.rfind(hanabi::links::kProjectPrefix, 0) == 0 ? 'P' : id[0];
    if ((entityKind == 'T' || entityKind == 'D' || entityKind == 'P') && app->client &&
        app->client->supports_graphql()) {
        const auto where = companion_container::route(
            entityKind, Settings::get().get_open_items_in(),
            Settings::get().get_native_diffs_choice(),
            Settings::get().get_tasks_in_companion(), hanabi::keys::cmd_or_ctrl_down());
        Pane* owner = painting_pane();
        if (where != companion_container::Destination::Browser && owner != nullptr &&
            owner->openSession) {
            companion_open::open(
                *app, owner->openSession->summary.id,
                companion_container::entity_payload(
                    entityKind, entityKind == 'P'
                                    ? id.substr(hanabi::links::kProjectPrefix.size())
                                    : id.substr(1)),
                where == companion_container::Destination::Overlay
                    ? companion_container::Posture::Overlay
                    : companion_container::Posture::Split,
                companion_container::kSplitWidth);
            return;
        }
        if (where != companion_container::Destination::Browser) return;
    }
    if (id.rfind(tp, 0) == 0) {
        // A thread this client holds opens in a tab, as a sidebar click
        // would; one it does not hold goes to the web app's page.
        const std::string sid = id.substr(tp.size());
        if (app->find_summary(sid) != nullptr) {
            app->requestOpenTab = sid;
            return;
        }
        // A SHORTCODE (`<web app>/HNB1042`) is not an id: ask the intern
        // graph which thread it names, as the web app's ShortcodeRedirect
        // does, then open that thread here if this Mac holds it -- else
        // the web page, which resolves the same code and says why.
        if (const auto code = api::shortcode::normalized(sid)) {
            const auto known = app->shortcodeResolved.find(*code);
            if (known != app->shortcodeResolved.end() &&
                app->find_summary(known->second) != nullptr) {
                app->requestOpenTab = known->second;
                return;
            }
            if (app->client && app->client->supports_graphql() &&
                !app->shortcodeFuture.valid()) {
                app->shortcodeCode = *code;
                app->shortcodeUrl = link_url(*app, id);
                auto c = app->client;
                const std::string body = api::shortcode::body(*code);
                app->shortcodeFuture = std::async(std::launch::async, [c, body] {
                    const auto r = c->graphql(body);
                    return r.ok ? api::shortcode::session_id(r.value) : std::string();
                });
                app->raise_toast("Finding that conversation\xe2\x80\xa6", "",
                                 AppComponent::ToastUndo::None);
                return;
            }
        }
    }
    hanabi::links::open(link_url(*app, id));
    // The browser is another app, and on a headless render there is no
    // browser at all — either way the transcript says what it just did.
    app->raise_toast("Opened " + (id.rfind(tp, 0) == 0 ? std::string("the thread") : id),
                     "", AppComponent::ToastUndo::None);
}

void MainPaneSystem::selectable_text(
    UIContext<InputAction>& ctx, Entity& el, std::string_view text,
    float fontPx, const hanabi::find_highlight::Leading& lead,
    std::span<const hanabi::run_text::Run> runs,
    float lineH, const std::string& face) {
    el.addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    // The listener above is empty: it exists so the element gets hover and
    // press plumbing for the drag-select, not because a paragraph is a
    // thing you can activate. afterhours reads "has a click listener" as
    // "is a keyboard tab stop", so without this every line of every
    // rendered turn joined the tab order -- and, since the focusable set
    // is a std::set rebuilt from scratch each frame, cost a red-black-tree
    // node malloc per line per frame (afterhours_gaps.md #183). Tabbing
    // through forty paragraphs to reach the composer was not a feature.
    el.addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
    if (el.has<afterhours::HasColor>())
        el.get<afterhours::HasColor>().skip_hover_override = true;
    el.addComponentIfMissing<afterhours::ui::HasCursor>(
        afterhours::ui::CursorType::Text);
    if (!el.has<afterhours::ui::UIComponent>()) return;
    const RectangleType r = painted_rect(el);
    // The selection update reads text on a press or its own drag, and
    // otherwise only checks the pointer against this rect. Don't copy
    // every visible line on frames where neither can happen.
    auto& selection = hanabi::text_select::state();
    if (ctx.mouse.just_pressed ||
        (selection.owner == el.id && selection.dragging)) {
        const std::string owned(text);
        hanabi::text_select::update(el.id, r, owned, fontPx, ctx.mouse.pos.x,
                                    ctx.mouse.pos.y, ctx.mouse.left_down,
                                    ctx.mouse.just_pressed, lead, runs, lineH,
                                    face);
    }
    // Test/screenshot only: adopt a pre-selected run the first time the
    // element that contains it renders. No-op unless HANABI_SELECT_DEMO is
    // set (see apply_test_knobs).
    AppComponent* sapp = app_singleton();
    if (sapp && !sapp->selectDemo.empty()) {
        const size_t at = text.find(sapp->selectDemo);
        if (at != std::string::npos) {
            auto& st = hanabi::text_select::state();
            st.owner = el.id;
            st.text = std::string(text);
            st.fontPx = fontPx;
            st.anchor = at;
            st.cursor = at + sapp->selectDemo.size();
            st.dragging = false;
            sapp->selectDemo.clear();
        }
    }
}

std::vector<std::string> MainPaneSystem::paintable_lines(const api::Message& m,
                                                bool rich) {
    std::vector<std::string> out;
    const std::string body = strip_inline_md(display_source(m));
    if (!rich) {
        // The user path renders one plain label, markers stripped.
        out.push_back(strip_inline_markers(body));
        return out;
    }
    // The assistant path mirrors render_rich_body's walk exactly: skip the
    // atomic blocks it hands to other renderers, and emit the visible text
    // of every ordinary line.
    size_t start = 0;
    while (start <= body.size()) {
        const size_t nl = body.find('\n', start);
        const size_t end = (nl == std::string::npos) ? body.size() : nl;
        const std::string line = body.substr(start, end - start);

        if (is_table_start(body, start)) {
            std::vector<std::vector<std::string>> rows;
            start = scan_table(body, start, &rows);
            continue;
        }
        if (is_code_fence(line)) {
            size_t p = (nl == std::string::npos) ? body.size() : nl + 1;
            while (p <= body.size()) {
                const size_t n2 = body.find('\n', p);
                const size_t e2 = (n2 == std::string::npos) ? body.size()
                                                            : n2;
                if (is_code_fence(body.substr(p, e2 - p))) {
                    p = (n2 == std::string::npos) ? body.size() : n2 + 1;
                    break;
                }
                if (n2 == std::string::npos) { p = body.size() + 1; break; }
                p = n2 + 1;
            }
            start = p;
            continue;
        }
        // Display math is painted as its typeset (or preserved) lines.
        if (const auto math = hanabi::display_math::block_at(body, start)) {
            for (const std::string& drawn : display_math_drawn(math->source))
                out.push_back(drawn);
            start = math->after;
            continue;
        }
        // A markdown image line is drawn as a picture or a chip, never
        // as text (render_md_image), so its alt and address are not
        // matches, and the walk skips it as the draw does.
        if (hanabi::md_image::parse_line(line)) {
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        // A heading is painted — with its own find band — so what it
        // paints, the text without the hashes, is what may be counted.
        if (md_heading_level(line) > 0) {
            out.push_back(md_heading_text(line));
            if (nl == std::string::npos) break;
            start = nl + 1;
            continue;
        }
        if (!line.empty()) out.push_back(md_to_spans(line).visible);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

float MainPaneSystem::sticky_prompt_strip(UIContext<InputAction>& ctx,
                                          Entity& parent, AppComponent& app,
                                          Pane& pane,
                                          const model::TranscriptLedger& led,
                                          float ledgerOriginY, float scrollY,
                                          float listTop, float gutter,
                                          float colW) {
    if (!Settings::get().get_pin_prompt_at_top() || led.rows() == 0 ||
        colW < 80.0f)
        return 0.0f;
    const float top = scrollY - ledgerOriginY;
    const model::StickyPrompt* prompt =
        pane.stickyPromptMemo.governing(led.visible_row_at(top));
    if (prompt == nullptr || prompt->row >= led.rows()) return 0.0f;
    // The prompt itself is still on screen, at least in part. A strip
    // repeating it would be a second header for a thing the reader can
    // already see, so the strip only exists in the gap it fills.
    if (led.geom(prompt->row).hidden ||
        led.top_of(prompt->row) + led.geom(prompt->row).total() > top + 0.5f)
        return 0.0f;

    constexpr float kStripH = 32.0f;
    const int paneIndex = pane_index(app, pane);
    const std::string suffix =
        paneIndex == 0 ? "" : "_" + std::to_string(paneIndex + 1);
    const std::string label = "Prompt  \xc2\xb7  " + prompt->label;
    auto strip = button(ctx, mk(parent, 7490),
        ComponentConfig{}.with_label(label)
            .with_size(ComponentSize{pixels(colW), pixels(kStripH)})
            .with_absolute_position()
            .with_translate(gutter, listTop + 6.0f)
            .with_text_inset(10.0f, 0.0f)
            .with_custom_background(theme::header())
            .with_custom_hover_bg(theme::hover_over(theme::header()))
            .with_border(theme::border(), pixels(1.0f))
            .with_corner_radius(hanabi::surface::kMenuCorner)
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_render_layer(8)
            .with_debug_name("sticky_prompt" + suffix));
    hanabi::a11y::set_name(strip.ent(),
                           "Go to this turn's prompt: " + prompt->label);
    if (strip) pane.stickyScrollPending = *prompt;
    return kStripH + 6.0f;
}

void MainPaneSystem::find_bar(UIContext<InputAction>& ctx, Entity& parent,
              AppComponent& app, Pane& pane, float paneW, int matchCount,
              const find_ops::Query& q, float topOffset) {
    constexpr float kInputW = 176.0f;
    constexpr float kTallyW = 76.0f;
    constexpr float kButtonW = 26.0f;
    constexpr float kBarW = 8.0f + kInputW + 6.0f + kTallyW +
                            kButtonW * 2.0f + 4.0f + kButtonW + 6.0f;
    constexpr float kBarH = 38.0f;
    const float bx = std::max(12.0f, paneW - kBarW - 18.0f);
    auto bar = div(ctx, mk(parent, 7500),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kBarW), pixels(kBarH)})
            .with_absolute_position()
            .with_translate(bx, 52.0f + topOffset)
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(6), .left = pixels(8)})
            .with_custom_background(theme::panel_bg())
            .with_border(theme::border(), pixels(1.0f))
            .with_corner_radius(hanabi::surface::kMenuCorner)
            .with_render_layer(9)
            .with_debug_name("find_bar"));

    ctx.theme.secondary = theme::over(theme::panel_bg_2(),
                                      theme::panel_bg());
    ctx.theme.surface = ctx.theme.secondary;
    ctx.theme.font = theme::text_primary();
    // Re-asserted, not inherited: ctx.theme is one global struct read at
    // render time, so whatever the sidebar left in font_muted is what this
    // pane's muted text gets (gap #90).
    ctx.theme.font_muted = theme::text_faint();
    // No padding on the field: text_input's own inner element is sized to
    // the element's OUTER width, so any padding here makes the child wider
    // than the content box it sits in and afterhours warns every frame
    // (and warns is the good case — it also re-solves the layout). The
    // inset comes from the bar's padding instead.
    auto findField = hanabi::ui::edged_text_input(
        ctx, mk(bar.ent(), 1), pane.findQuery,
        hanabi::surface::field(kInputW, 9, 28.0f)
            .with_font_size(theme::type::chrome_points(theme::type::INPUT_PT)), "find_input",
        // The input face at 12. Half the field's height was raw 14,
        // which drew 10.9pt and never moved with anything.
        theme::type::chrome_points(theme::type::INPUT_PT));
    if (pane.findFocusPending) {
        pane.findFocusPending = false;
        ctx.set_focus(focusable_field(findField.ent()), afterhours::ui::FocusSource::Grab);
    }
    // Enter steps to the next match, Shift+Enter to the previous one,
    // through the same step Cmd+G and the chevrons use. The activation
    // router gives find's Enter to nobody, so the bar reads it itself
    // while its own field holds the caret.
    if (findField.ent().has<afterhours::text_input::HasTextInputState>() &&
        findField.ent().get<afterhours::text_input::HasTextInputState>().is_focused &&
        hanabi::keys::pressed(hanabi::keys::kEnter))
        apply_find_step(pane, hanabi::keys::shift_down()
                                  ? hanabi::find_nav::Step::Prev
                                  : hanabi::find_nav::Step::Next);

    // "3 of 12" over the rows this pane holds. A zero says "none loaded"
    // while older history is still behind them and "no matches" only once
    // the thread is whole (find_operators.h).
    const std::string tally = find_ops::tally_label(
        q, !pane.findQuery.empty(), pane.findIndex, matchCount,
        pane.hasMoreOlder);
    auto tallyRow = div(
        ctx, mk(bar.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kTallyW), pixels(16)})
            .with_margin(Margin{.left = pixels(6)})
            .with_padding(Padding{.left = pixels(afterhours::ui::kTextInset)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_render_layer(9)
            .with_roundness(0.0f)
            .with_debug_name("find_tally"));
    hanabi::a11y::set_name(tallyRow.ent(), tally);
    numeric_text::render(ctx, tallyRow.ent(), tally, 16.0f,
                         theme::text_faint(), theme::type::CHROME_BODY_PT,
                         false, afterhours::colors::FontWeight::Regular,
                         kTallyW - afterhours::ui::kTextInset, false, 9);

    const bool navigable = matchCount > 0;
    auto step = [&](int id, bool up) {
        auto b = button(ctx, mk(bar.ent(), id),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(kButtonW), pixels(kButtonW)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_render_layer(9)
                .with_on_draw_fg([up, navigable](RectangleType r) {
                    // A chevron, drawn rather than typed: the font has no
                    // triangles (gap #48). Up = previous match.
                    const theme::Color c = navigable
                                               ? theme::text_secondary()
                                               : theme::text_faint();
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    const float h = 3.2f;
                    if (up)
                        afterhours::draw_triangle(
                            afterhours::vec2{cx, cy - h},
                            afterhours::vec2{cx + h, cy + h},
                            afterhours::vec2{cx - h, cy + h}, c);
                    else
                        afterhours::draw_triangle(
                            afterhours::vec2{cx - h, cy - h},
                            afterhours::vec2{cx + h, cy - h},
                            afterhours::vec2{cx, cy + h}, c);
                })
                .with_debug_name(up ? "find_prev" : "find_next"));
        hanabi::a11y::set_name(b.ent(), up ? "Previous match"
                                           : "Next match");
        if (b && navigable) {
            apply_find_step(pane, up ? hanabi::find_nav::Step::Prev
                                     : hanabi::find_nav::Step::Next);
        }
    };
    step(3, true);
    step(4, false);

    auto close = button(ctx, mk(bar.ent(), 5),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(kButtonW), pixels(kButtonW)})
            .with_margin(Margin{.left = pixels(4)})
            .with_custom_background(theme::panel_bg_2())
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(hanabi::surface::kControlCorner)
            .with_render_layer(9)
            .with_on_draw_fg(hanabi::icons::draw_fg(
                "close", "\xc3\x97", theme::text_secondary(), 12.0f))
            .with_debug_name("find_close"));
    if (close) {
        pane.findOpen = false;
        pane.findIndex = 0;
        pane.findCurrent = {};
        app.refocusComposer = true;
    }

    // An operator we do not have would otherwise vanish into the plain
    // text and quietly widen the search — the query would say one thing
    // and the tally another. Say so instead, under the bar so the row's
    // fixed width is untouched.
    //
    // The same slot carries what the tally can't: the history behind the
    // loaded rows wasn't searched, whether the count above found some of
    // the query or none of it (docs/SEARCH.md S9). That caveat used to be
    // a faint line the reader could do nothing with from here -- the
    // control that settles it sits at the top of the transcript, which is
    // exactly where somebody mid-search isn't. The panel borrows that
    // control's own request instead of growing a second paging path, so
    // the anchor, the failure banner and the one-fetch-at-a-time rule are
    // the transcript's, unchanged. While the page is in flight the panel
    // says so and offers nothing to press twice.
    float underBarH = 0.0f;
    const float underBarY = 52.0f + topOffset + kBarH + 4.0f;
    if (q.invalid) {
        underBarH = 16.0f;
        div(ctx, mk(parent, 7501),
            ComponentConfig(find_ops::kHint)
                .with_size(ComponentSize{pixels(kBarW), pixels(16)})
                .with_absolute_position()
                .with_translate(bx, underBarY)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_debug_name("find_hint"));
    } else if (const auto history = find_ops::history_note(
                   q, pane.hasMoreOlder,
                   pane.loadingOlder || pane.requestLoadOlder);
               history != find_ops::History::None) {
        constexpr float kPanelH = 32.0f;
        constexpr float kLoadW = 92.0f;
        underBarH = kPanelH;
        auto panel = div(ctx, mk(parent, 7501),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kBarW), pixels(kPanelH)})
                .with_absolute_position()
                .with_translate(bx, underBarY)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(6),
                                      .left = pixels(10)})
                .with_custom_background(theme::panel_bg())
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(hanabi::surface::kMenuCorner)
                .with_render_layer(9)
                .with_debug_name("find_elsewhere"));
        const bool paging = history == find_ops::History::Loading;
        const char* note = paging ? find_ops::kLoadingHistoryNote
                                  : find_ops::kElsewhereNote;
        auto text = div(ctx, mk(panel.ent(), 1),
            ComponentConfig{}
                .with_label(note)
                .with_size(ComponentSize{
                    pixels(kBarW - 16.0f - (paging ? 0.0f : kLoadW + 6.0f)),
                    pixels(16)})
                .with_text_inset(0.0f, 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_roundness(0.0f)
                .with_debug_name("find_elsewhere_text"));
        hanabi::a11y::set_name(text.ent(), note, hanabi::a11y::Role::None);
        if (!paging) {
            auto load = button(ctx, mk(panel.ent(), 2),
                ComponentConfig{}.with_label("Load earlier")
                    .with_size(ComponentSize{pixels(kLoadW), pixels(24)})
                    .with_margin(Margin{.left = pixels(6)})
                    .with_text_inset(0.0f, 0.0f)
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(theme::message_link())
                    .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                    .with_alignment(TextAlignment::Center)
                    .with_corner_radius(hanabi::surface::kControlCorner)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_render_layer(9)
                    .with_debug_name("find_load_earlier"));
            hanabi::a11y::set_name(load.ent(), "Load earlier messages");
            if (load) pane.requestLoadOlder = true;
        }
    }

    // Test-only (HANABI_FIND_AUDIT=1): the previous frame's painted bands,
    // so a script can assert the tally against the highlighting instead of
    // against a second reading of the same counting code.
    const int bands = hanabi::find_highlight::take_band_count();
    if (hanabi::test_hooks::find_audit())
        div(ctx, mk(parent, 7502),
            ComponentConfig{}
                .with_label("bands " + std::to_string(bands))
                .with_size(ComponentSize{pixels(kBarW), pixels(16)})
                .with_absolute_position()
                .with_translate(bx, underBarY + underBarH + 2.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::chrome_points(theme::type::CHROME_BODY_PT))
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_debug_name("find_audit"));
}

void MainPaneSystem::render_pane_header(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, Pane& pane, float paneW) {
    const auto& sum = pane.openSession->summary;
    const bool running = sum.state == api::ThreadState::Running;
    auto band = div(ctx, mk(parent, 40),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(40)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(8), .right = pixels(16),
                                  .bottom = pixels(8), .left = pixels(16)})
            .with_custom_background(theme::header())
            .with_roundness(0.0f)
            .with_render_layer(2)
            .with_debug_name("pane_header_" + std::to_string(pane_index(app, pane))));
    // The mark beside the title, only where there's something to
    // report. An idle thread used to wear a grey square in a 16pt
    // slot that pushed every title 27pt right of the band's edge,
    // and a working one wore a blue arc spinner -- or, under Faces, a
    // face the reference never puts here. The catalog row speaks
    // where there is one, since it's the copy the list polls keep
    // current.
    const api::SessionSummary* catalog = app.find_summary(sum.id);
    const api::SessionSummary& status_of = catalog != nullptr ? *catalog : sum;
    const auto glyph = ecs::model::status_glyph(status_of);
    const auto mark = hanabi::transcript_chrome::header_mark(glyph);
    using Mark = hanabi::transcript_chrome::HeaderMark;
    const float markW = mark == Mark::None ? 0.0f
                        : mark == Mark::WorkingDot ? 7.0f
                                                   : 12.0f;
    const float markGap = mark == Mark::None ? 0.0f
                          : mark == Mark::WorkingDot ? 8.0f
                                                     : 6.0f;
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
    if (mark == Mark::Status && hanabi::status_mark::faces_on())
        if (const auto mk3 = hanabi::faces::mark_for(
                glyph, status_of.tag == api::ThreadTag::Failed)) {
            const auto& motion = hanabi::status_mark::faces_motion();
            hanabi::status_mark::header_marks_seen()[sum.id] = {
                *mk3, hanabi::faces::plays(*mk3, motion.reduceMotion,
                                         motion.appActive,
                                         motion.windowVisible)};
        }
#endif
    if (mark != Mark::None)
        div(ctx, mk(band.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(markW), pixels(24)})
                .with_margin(Margin{.right = pixels(markGap)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([mark, glyph,
                                  failed = status_of.tag == api::ThreadTag::Failed](RectangleType rc) {
                    if (mark == Mark::WorkingDot) {
                        afterhours::draw_circle_v(
                            {rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f},
                            3.5f, theme::warning());
                        return;
                    }
                    hanabi::status_mark::draw(rc, glyph, theme::header(), failed);
                })
                .with_debug_name(mark == Mark::WorkingDot
                                     ? "pane_header_working_dot"
                                     : "pane_header_mark"));
    const float workingW = running
        ? theme::text_px("Working", theme::type::CHROME_BODY) + 16.0f
        : 0.0f;
    const float actionsW =
        24.0f * 4.0f + 8.0f * 3.0f + (running ? workingW + 8.0f : 0.0f);
    const std::string headerTitle = fmtutil::display_title(sum.title);
    ComponentConfig titleCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_label(headerTitle)
            .with_size(ComponentSize{
                pixels(std::max(0.0f, paneW - 32.0f - markW - markGap - actionsW)), pixels(24)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg()
            .with_custom_text_color(theme::color::to_color(theme::roles().header_ink))
            .with_font_size(theme::type::CHROME_BODY)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("pane_header_title"));
    // The same picture the row and tab drew, so opening a chat
    // doesn't turn its name back into a diamond. The renderer's own
    // ellipsis prices inline boxes, so a narrow pane still cuts the
    // title in the right place.
    hanabi::title_emoji::apply(
        titleCfg, headerTitle,
        theme::color::to_color(theme::roles().header_ink),
        theme::type::EMPHASIS);
    div(ctx, mk(band.ent(), 2), titleCfg);
    if (running)
        div(ctx, mk(band.ent(), 3),
            ComponentConfig{}
                .with_label("Working")
                .with_size(ComponentSize{pixels(workingW), pixels(19)})
                .with_margin(Margin{.right = pixels(8)})
                .with_text_inset(0.0f, 0.0f)
                .with_custom_background(theme::over_opacity(
                    theme::roles().canvas, theme::header(), 0.40))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_corner_radius(9.5f)
                .with_debug_name("pane_header_working"));
    const auto action = [&](int id, const char* icon, const char* dbg,
                            const char* name) {
        auto btn = button(ctx, mk(band.ent(), id),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(24), pixels(24)})
                .with_margin(Margin{.left = pixels(id == 4 ? 0.0f : 8.0f)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::header()))
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([id, icon](RectangleType r) {
                    const theme::Color ink =
                        theme::color::to_color(theme::roles().header_icon);
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    if (id == 5) {
                        // A chain link: two capsule outlines on the
                        // diagonal, overlapping where they meet. Two
                        // plain rings read as a nodes glyph, which is
                        // a different promise from copying a link.
                        const float d = 0.7071f;
                        const auto capsule = [&](float mx, float my) {
                            const float r = 2.7f, half = 2.4f, t = 1.5f;
                            const float ax = mx - d * half, ay = my + d * half;
                            const float bx = mx + d * half, by = my - d * half;
                            afterhours::draw_line_ex({ax + d * r, ay + d * r},
                                                     {bx + d * r, by + d * r}, t, ink);
                            afterhours::draw_line_ex({ax - d * r, ay - d * r},
                                                     {bx - d * r, by - d * r}, t, ink);
                            afterhours::draw_ring_segment(ax, ay, r - t, r, 45.0f, 225.0f, 16, ink);
                            afterhours::draw_ring_segment(bx, by, r - t, r, 225.0f, 405.0f, 16, ink);
                        };
                        capsule(cx - 2.6f, cy + 2.6f);
                        capsule(cx + 2.6f, cy - 2.6f);
                    } else if (id == 6) {
                        for (float dx : {-5.0f, 0.0f, 5.0f})
                            afterhours::draw_circle_v({cx + dx, cy}, 1.3f, ink);
                    } else if (id == 7) {  // to the start
                        afterhours::draw_line_ex({cx - 6.0f, cy - 6.0f},
                                                 {cx + 6.0f, cy - 6.0f}, 1.1f, ink);
                        afterhours::draw_line_ex({cx, cy + 6.5f}, {cx, cy - 3.0f}, 1.1f, ink);
                        afterhours::draw_line_ex({cx - 3.5f, cy + 0.5f}, {cx, cy - 3.0f}, 1.1f, ink);
                        afterhours::draw_line_ex({cx + 3.5f, cy + 0.5f}, {cx, cy - 3.0f}, 1.1f, ink);
                    } else {
                        hanabi::icons::draw_at(icon, cx, cy, 14.0f, ink);
                    }
                })
                .with_debug_name(dbg));
        hanabi::a11y::set_name(btn.ent(), name);
        return btn;
    };
    if (action(4, "search", "pane_header_search", "Search in thread"))
        pane.findOpen = true;
    // Four actions, the reference's four. The Companion keeps its
    // command, its menu row and its composer chip; a fifth layers
    // glyph here crowded the icon row 31pt early at every width.
    if (action(5, "network", "pane_header_link", "Copy link"))
        hanabi::clipboard::set_text(link_url(app, sum.id));
    if (action(6, "sliders", "pane_header_menu", "Thread menu")) {
        app.rowMenuOpen = true;
        app.rowMenuSessionId = sum.id;
        app.rowMenuX = ctx.mouse.pos.x;
        app.rowMenuY = ctx.mouse.pos.y;
    }
    if (action(7, "", "pane_header_jump", "Jump to start")) {
        pane.scrollTopPending = true;
        seeded_latch(model::pane_states().touch(
            view_key(app, pane, sum.id))).follow = false;
    }
}

}  // namespace ecs
