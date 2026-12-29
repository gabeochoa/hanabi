// The composer alone. It's 3,600 lines of one function, which is a
// unit by itself however you slice the rest.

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

void MainPaneSystem::render_composer(UIContext<InputAction>& ctx, Entity& parent,
                     AppComponent& app, int paneIndex, float paneW,
                     float composerH, bool kickoff,
                     float absX, float absY) {
    (void)kickoff;  // the target below is this pane's own answer
    const theme::PaneScope paneTheme =
        pane_theme_scope(app.panes[static_cast<std::size_t>(app.clamp_pane(paneIndex))].selectedId);
    // THIS pane's composer. In a split there are two, one under each
    // pane, each with its own draft, attachments and target; the one in
    // the focused pane is "active" and keeps the unsuffixed debug names
    // every script addresses, the other's carry `_other` -- so a click on
    // the other pane's field, which focuses that pane, swaps the names
    // the next frame and "composer_reply_input" is always the field with
    // the caret's pane.
    paneIndex = app.clamp_pane(paneIndex);
    grow_composer_memory(app.panes.size());
    Pane& ownPane = app.panes[static_cast<std::size_t>(paneIndex)];
    // Which composer is THE composer, for naming and for the widgets
    // that only one pane may own. Normally the focused pane's -- but a
    // pane showing a surface HAS no composer, so when the caret is over
    // there the live composer is the other pane's, and it takes the
    // plain name rather than leaving the only usable box called
    // "_other".
    const int focused = app.clamp_pane(app.focusedPane);
    const bool focusedIsSurface =
        model::is_surface_tab(app.panes[static_cast<std::size_t>(focused)].selectedId) &&
        !model::is_new_panel(app.panes[static_cast<std::size_t>(focused)].selectedId);
    const bool activeComposer =
        focusedIsSurface ? paneIndex != focused : paneIndex == focused;
    const auto cname = [activeComposer](const char* base) {
        return activeComposer ? std::string(base) : std::string(base) + "_other";
    };
    const bool ownsPopovers = app.composerPopoverPane == paneIndex;
    // KICKOFF mode: rendered on the Home landing screen (no thread open) so
    // you can start typing the moment the app opens — every daily-driver
    // chat app has a persistent input on its landing view. In kickoff mode
    // Send/Enter route to app.requestKickoffPrompt (create_session), NOT the
    // reply path (which needs an open selectedId). The loader opens the new
    // thread as a tab, so the view transitions Home -> Chat automatically.
    // PER-THREAD persistent drafts. One composer instance renders whichever
    // thread is active, so a single shared draft would leak thread A's
    // half-typed reply into thread B on a tab switch. Key the draft by
    // session id and bind a reference to THIS thread's slot, so each thread
    // keeps its own in-progress reply (kept function-local to avoid growing
    // AppComponent; the map is small — one short string per opened thread).
    const api::OutgoingTarget composerTarget =
        app.composer_target_for(paneIndex);
    const bool targetKickoff = composerTarget.session_id.empty();
    // A new conversation types at 16 and a reply at 12. The parameter
    // this function takes describes the focused pane, which in a split
    // isn't necessarily this one, so the target decides.
    const bool capsule = targetKickoff && app.view == SmartView::Chat;
    const ComposerTypeScope composerType(targetKickoff, capsule);
    const std::string& draftKey = composerTarget.draft_key;
    const std::string composerStateKey = model::pane_key(
        composerTarget.pane_index, composerTarget.draft_key);
    model::PaneState& composerState =
        model::pane_states().touch(composerStateKey);
    std::string& replyDraft = composerState.replyDraft;
    const std::string persistedDraftKey = model::persisted_reply_key(
        composerTarget.pane_index, composerTarget.draft_key);
    if (!draftKey.empty() && !composerState.replyDraftLoaded) {
        const api::disk_cache::Draft saved =
            api::disk_cache::load_draft_state(persistedDraftKey);
        if (replyDraft.empty()) replyDraft = saved.text;
        if (composerState.attachments.empty())
            composerState.attachments = saved.attachments;
        composerState.persistedReplyDraft = replyDraft;
        composerState.persistedAttachments = composerState.attachments;
        composerState.replyDraftLoaded = true;
        composerState.lastSlashDraft = replyDraft;
    }
    if (!targetKickoff && !draftKey.empty()) {
        if (const std::string* rescued = app.askRescued.find(draftKey)) {
            replyDraft = replyDraft.empty()
                             ? *rescued
                             : replyDraft + "\n" + *rescued;
            api::disk_cache::save_draft(persistedDraftKey, replyDraft);
            composerState.persistedReplyDraft = replyDraft;
            app.askRescued.clear(draftKey);
        }
    }
    model::PaneState& history = composerState;
    if (!targetKickoff &&
        app.heldEditsLoaded.insert(composerTarget.session_id).second) {
        if (const auto held = api::disk_cache::load_held_edit(composerTarget.session_id)) {
            app.heldEdits[composerTarget.session_id] = *held;
            history.editingQueued = held->input;
            history.stashedDraft = held->stashed_draft;
            if (replyDraft.empty()) replyDraft = held->original;
        }
    }

    // Consume a welcome-screen suggestion-chip seed into the new-task draft
    // (once). Applies to the new-task composers (kickoff Home composer or
    // the empty-key overlay) so it never overwrites a real thread's
    // in-progress reply.
    if (!app.welcomeSeed.empty() && targetKickoff) {
        replyDraft = app.welcomeSeed;
        app.welcomeSeed.clear();
    }

    // The keystroke that started this message, typed before the field had
    // the caret (ecs/focus_routing.h). Only the pane it was typed at
    // adopts it: in a split the other composer must not grow a letter.
    // Hold the seed while a thread switch is pending: this pane still
    // shows the old thread on that frame, and the run was typed at the
    // new one.
    if (!app.typedSeed.empty() && app.requestOpenTab.empty() && !ctx.mouse.just_released &&
        composerTarget.pane_index == app.clamp_pane(app.focusedPane)) {
        replyDraft += app.typedSeed;
        app.typedSeed.clear();
    }

    // Screenshot affordance: HANABI_REPLY_DEMO=<text> seeds the draft ONCE
    // so a headless capture can photograph the composer's ENABLED (primary)
    // Send. Mirrors HANABI_VIEW / HANABI_AUTH_DEMO: ignored when unset, no
    // network. Seeded a single time — and only once a thread is actually
    // open (draftKey non-empty), so it lands in the visible thread's slot
    // rather than the empty-key slot on an early pre-load frame. Live typing
    // still owns the field afterward.
    static bool replyDemoSeeded = false;
    if (!replyDemoSeeded && !draftKey.empty()) {
        if (const char* d = std::getenv("HANABI_REPLY_DEMO"); d && *d) {
            replyDemoSeeded = true;
            replyDraft = d;
        }
    }
    static bool attachmentDemoSeeded = false;
    if (!attachmentDemoSeeded && app.view == SmartView::Chat &&
        ownPane.openSession) {
        if (const char* a = std::getenv("HANABI_ATTACH_DEMO"); a && *a) {
            auto staged = api::attachments::stage(a);
            if (staged.ok) {
                attachmentDemoSeeded = true;
                auto retained =
                    api::disk_cache::retain_attachment(staged.value);
                if (retained.ok)
                    staged_attachments(app).push_back(
                        std::move(retained.value));
            }
        }
    }

    // A recognised key leaves the draft the frame it's seen, however
    // it got there -- pasted, typed, restored from the draft file, or
    // recalled from history. Only its label stays, on the chip below,
    // and the send holds until the reader removes that chip. Running
    // here covers what the draft arrived with; the same routine runs
    // again after the field takes input and once more before the draft
    // is persisted, so a paste can't reach the draft file on the frame
    // it lands.
    const auto quarantine_reply = [&]() {
        if (composerState.secretScanDone &&
            replyDraft == composerState.secretScanned)
            return false;
        auto held = hanabi::redact::quarantine_secrets(replyDraft);
        composerState.secretScanDone = true;
        composerState.secretScanned = held.text;
        if (held.labels.empty()) return false;
        replyDraft = std::move(held.text);
        composerState.heldSecrets.insert(
            composerState.heldSecrets.end(),
            std::make_move_iterator(held.labels.begin()),
            std::make_move_iterator(held.labels.end()));
        return true;
    };
    quarantine_reply();

    // Screenshot affordance: HANABI_SEND_DEMO=<text> fires an actual reply
    // ONCE (sets the one-shot requestSendPrompt) so a headless capture over
    // the render frames shows the appended User + synthetic Assistant turn.
    // Loader runs before this system each frame, so the exchange lands a
    // frame or two later — well within the capture's 45-frame budget.
    // Ignored when unset; no network (the mock generates the reply).
    static bool sendDemoFired = false;
    if (!sendDemoFired && !targetKickoff) {
        if (const char* d = std::getenv("HANABI_SEND_DEMO"); d && *d) {
            sendDemoFired = true;
            app.requestSend = snapshot_composer_message(app, d,
                                                        composerTarget);
        }
    }

    // Screenshot affordance: HANABI_STREAM_DEMO=<text> fires a STREAMED
    // reply ONCE (sets the one-shot requestStreamPrompt) so a headless
    // capture shows the live token-by-token bubble. Pair it with
    // HANABI_STREAM_DEMO_MAXTOKENS=<K> (read in the loader) to FREEZE the
    // drain after K tokens for the mid-stream shot; leave it unset for the
    // completed shot. Ignored when unset; no network (the mock streams).
    static bool streamDemoFired = false;
    const auto& composerPane =
        app.panes[static_cast<std::size_t>(composerTarget.pane_index)];
    const bool composerTargetLoaded =
        composerPane.openSession &&
        composerPane.openSession->summary.id == composerTarget.session_id;
    if (!streamDemoFired && !targetKickoff && composerTargetLoaded &&
        app.client_for(composerTarget.session_id) &&
        app.client_for(composerTarget.session_id)->supports_stream()) {
        if (const char* d = std::getenv("HANABI_STREAM_DEMO"); d && *d) {
            streamDemoFired = true;
            app.requestStream = snapshot_composer_message(app, d,
                                                          composerTarget);
        }
    }

    const api::Client* composerOwner = composerTarget.session_id.empty()
                                           ? app.client.get()
                                           : app.client_for(composerTarget.session_id);
    const bool canSend = composerOwner && composerOwner->supports_send();
    const bool providerChat =
        !targetKickoff && api::chat_provider::is_id(composerTarget.session_id);
    const auto outgoing = [&](const std::string& text) {
        return snapshot_composer_message(app, text, composerTarget);
    };
    const std::string& openId = composerTarget.session_id;
    const ecs::model::Brake brake = ecs::model::brake_for(
        openId, app.find_summary(openId),
        !targetKickoff &&
                app.panes[static_cast<std::size_t>(composerTarget.pane_index)]
                    .openSession &&
                app.panes[static_cast<std::size_t>(composerTarget.pane_index)]
                        .openSession->summary.id == openId
            ? &*app.panes[static_cast<std::size_t>(composerTarget.pane_index)]
                   .openSession
            : nullptr,
        app.halt_confirmation_note(openId));
    if (AppComponent::halt_log_on() &&
        (brake.caption.find("confirmed") != std::string::npos ||
         app.captionLogArm.count(openId))) {
        const auto& tp = app.panes[static_cast<std::size_t>(composerTarget.pane_index)];
        std::fprintf(stderr,
                     "[halt] composer pane=%d openId='%s' engaged=%d full='%s' note='%s' open=%s "
                     "halted=%d by='%s' contained=%d ui_build_frame=%zu\n",
                     composerTarget.pane_index, openId.c_str(), brake.engaged ? 1 : 0,
                     brake.caption.c_str(), app.halt_confirmation_note(openId).c_str(),
                     tp.openSession ? tp.openSession->summary.id.c_str() : "(none)",
                     tp.openSession ? (tp.openSession->halted ? 1 : 0) : -1,
                     tp.openSession ? tp.openSession->halted_by.c_str() : "",
                     tp.openSession ? (tp.openSession->halt_contained ? 1 : 0) : -1,
                     afterhours::ui::imm::ui_build_frame);
    }

    std::optional<AppComponent::ComposerSubmission> slashSubmit;
    bool clearFieldAfterSubmit = false;
    std::optional<std::string> restoreFieldAfterSubmit;
    // A submission is taken by the composer of the pane it targets, so
    // the field that was typed in is the one cleared; with one composer
    // on screen (no split) that composer takes whatever is pending.
    const bool submissionIsMine =
        app.composerSubmit &&
        (!app.splitOpen ||
         app.composerSubmit->message.target.pane_index == paneIndex);
    if (submissionIsMine) {
        auto routed = route_submission(
            app, std::move(*app.composerSubmit));
        app.composerSubmit.reset();
        slashSubmit = std::move(routed.slash);
        if (routed.field && routed.field->first == composerTarget) {
            if (routed.field->second.empty()) clearFieldAfterSubmit = true;
            else restoreFieldAfterSubmit = routed.field->second;
        }
    }
    // Sending ends when the server answers. A live stream after that
    // is the agent working, and saying "sending" for the whole turn
    // was the status lying in the place the reader looks for it.
    const bool inFlight = targetKickoff ? app.kickoffPending
                                         : app.sending_for(openId);
    const bool working = !targetKickoff && app.streamActive &&
                         app.streamSessionId == openId && app.streamAccepted;
    const bool sending = inFlight && !working;
    const bool hasText = !replyDraft.empty();
    const size_t queued = targetKickoff ? 0
        : app.queue_rows(openId, ownPane.openSession ? &*ownPane.openSession : nullptr).size();
    const bool hasContent = hasText || !composerState.attachments.empty();
    // The loader QUEUES a send that arrives while one is in flight (FIFO,
    // drained when the current turn finishes), so Send stays enabled during
    // a send — you can line up the next message. Only truly-unavailable
    // (no backend / empty field) disables it. Kickoff needs supports_send
    // (create_session shares the chat_path) and no in-flight kickoff.
    // A held secret blocks the button the same way the router blocks
    // Return: the rest of the message doesn't go until the chip is
    // removed, because the reader may not know a key was in it at all.
    const bool sendEnabled =
        composerState.heldSecrets.empty() &&
        (targetKickoff ? (canSend && hasContent && !app.kickoffPending)
                       : (canSend && hasContent && !brake.refuses_input));

    // Two-step Escape's own sentence outranks everything: the reader
    // pressed a key half a second ago and the whole point of the arm is
    // that they are told before the second press destroys anything.
    // The escape input is built ONCE, here, and every reader below asks
    // it rather than re-deriving "is there anything here" from the text
    // alone -- which is exactly how the attachment-only draft slipped
    // through the empty arm and closed the surface.
    model::ComposerEscapeInput escapeIn;
    escapeIn.slot = composerStateKey;
    escapeIn.text = replyDraft;
    for (const api::Attachment& staged : composerState.attachments)
        escapeIn.attachments.push_back(staged.name);
    escapeIn.now_ms = model::escape_now_ms();
    if (paneIndex == app.focusedPane)
        app.composerHasContent = escapeIn.has_content();
    const bool escapeArmed = app.composerEscape.armed_for_now(
        composerStateKey, escapeIn.identity(), escapeIn.now_ms);
    // A create that came back refused hands its reason to the composer it
    // was typed in, not to whichever one happens to be on screen.
    const bool restoreHere = app.composerRestore.live() &&
                             app.composerRestore.target == composerTarget;

    // THE ONE NOTICE CHANNEL, filled in slot order (ecs/composer_notice.h).
    // Four sources that used to be three unrelated places -- a caption, a
    // note under the chips, and a toast -- with nothing dismissible and no
    // slot at all for a failed send.
    model::ComposerNotices& notices = composerState.notices;
    notices.send = restoreHere ? app.composerRestore.notice : std::string();
    if (!targetKickoff) {
        const std::size_t held = app.outboxRetry.count_for(openId);
        notices.outbox = held > 0 && !composerState.outboxNoticeDismissed
                             ? model::outbox_notice(
                                   held, app.outboxRetry.attempts_for(
                                             openId, app.sendingMessage))
                             : std::string();
    } else {
        notices.outbox.clear();
    }
    notices.command =
        app.slashNoticePane == paneIndex ? app.slashNotice : std::string();
    notices.attachment = composerState.attachmentNotice;
    const bool noticeHere = notices.any();

    // Sentences stand on the shelf, controls stand in the row. A
    // notice priced into the toolbar shed chip words for its whole
    // length and then stacked the dock when even that wasn't enough,
    // which is how a long slash answer turned a 98 dock into three
    // rows. The reference keeps notices, brakes and the rest above the
    // field, so the shelf wraps the sentence at the pane's width and
    // the bottom row never hears about it. Live conditions are the
    // other kind: "sending" and the send-key hint ride in whatever
    // room the settled row left, below.
    const std::string shelfCaption =
        escapeArmed ? model::armed_hint_for(escapeIn)
        : brake.engaged ? brake.caption
        : noticeHere ? notices.visible()
        : !canSend ? "read-only — this backend doesn't support replies"
        : history.editingQueued != 0
            ? "Editing this message — Return saves it, Esc cancels"
            : std::string();
    const float shelfCaptionPt =
        brake.engaged || (noticeHere && shelfCaption == notices.visible())
            ? theme::type::CHROME_BODY_PT
            : theme::type::STRIP_LABEL_PT;
    const float shelfControls =
        (noticeHere && shelfCaption == notices.visible() ? 20.0f : 0.0f) +
        (restoreHere && app.composerRestore.offerRetry
             ? theme::text_px("Retry", theme::type::chrome_points(12.0f),
                              theme::type::EMPHASIS) +
                   21.0f
             : 0.0f);
    const float shelfTextW = std::max(
        24.0f, paneW - kDockShelfInset * 2.0f - shelfControls);
    const std::vector<std::string> shelfLines =
        shelfCaption.empty()
            ? std::vector<std::string>{}
            : afterhours::ui::detail::wrap_text_to_width(
                  shelfCaption, shelfTextW, [&](const std::string& t) {
                      return numeric_text::width(t, shelfCaptionPt);
                  });
    const float shelfCaptionH =
        shelfLines.empty()
            ? 0.0f
            : static_cast<float>(shelfLines.size()) * 16.0f + 8.0f;
    const float secretH = composerState.heldSecrets.empty() ? 0.0f : 40.0f;

    // The dock is flush with its pane and takes the pane width; its
    // shelf, toolbar and ask card all stand at the same 14 inset. It
    // used to centre under the reading column, which is why this
    // comment once priced a 768 band -- the transcript kept that
    // column and the dock left it.
    const float composerGutter = kDockShelfInset;
    const float queueH = queue_h(app, paneIndex);
    const float attachH = attachments_h(app, composerTarget, paneW);
    float askContentH = app.lastPaneContentH;
    if (const model::ShellLeaf* leaf = shellFrame_.leaf_for_pane(paneIndex);
        leaf != nullptr && !leaf->group_selected) {
        const auto* layout = find_singleton<LayoutComponent>();
        askContentH = static_cast<float>(leaf->rect.height) -
                      (leaf->mini || layout == nullptr
                           ? shell::strip_height(leaf->mini)
                           : layout->tabStripHeight);
    }
    const AskPaneScope askScope(
        ownPane, paneW, askContentH,
        composer_base_h() + shelfCaptionH + secretH +
            attachH + composer_extra_h(composerRows_[static_cast<std::size_t>(paneIndex)]) +
            queueH,
        paneIndex == focused);
    const float askH = ask_card_h(app);
    const float fieldH = (capsule ? 15.0f : 3.0f) + composer_box_h(composerRows_[static_cast<std::size_t>(paneIndex)]);
    // The bands this frame will actually draw, over the height the
    // caller priced. Those disagree for exactly one frame whenever
    // a chip is staged outside the chat path -- the layout rect still
    // holds last frame's dock -- and the bar kept the old height
    // while its children took the new one, so the field, the hairline
    // and the toolbar all stood below the pane. Growing the bar
    // upward keeps its bottom where the pane's bottom is.
    {
        const float bandsH = queueH + askH + shelfCaptionH + secretH + attachH + fieldH +
                             (capsule ? 0.0f : 1.0f) +
                             (capsule ? 46.0f : 38.0f);
        if (bandsH > composerH) {
            if (absY >= 0.0f && !capsule) absY -= bandsH - composerH;
            composerH = bandsH;
        }
    }

    auto barCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(composerH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            // NO padding on the bar itself, and the gutter carried by each
            // content row instead. The bar used to own it, which made the
            // hairline below a child of the padded box and therefore only
            // as wide as the reading column — a 720px rule floating in a
            // 899px pane. The reference app's `Divider()` is a SIBLING of the padded
            // composer, so its rule runs the whole pane width and the
            // strip reads as a footer rather than as a card. Moving the
            // padding down one level is the only way to get both from one
            // flex column.
            //
            // No top padding either: the reference app's composer opens with that
            // rule flush to the top of the strip, and everything below is
            // measured from it (measured on the reference: rule y=851,
            // pill row y=861..878, input box y=884..930).
            .with_padding(Padding{.top = pixels(0),
                                  .right = pixels(0),
                                  .bottom = pixels(0),
                                  .left = pixels(0)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            // Render ABOVE the content (layer 2 > the content's default/1)
            // so a transcript whose scroll content overflows its clip can
            // never paint over the composer — it is always on top and
            // always visible (the owner: "it should just always render").
            .with_render_layer(2)
            .with_debug_name(cname("composer_bar")));
    // ABSOLUTE-PIN to the pane bottom in SCREEN coords when the caller
    // passes absX/absY. As a flex sibling, a tall transcript that overflows
    // the content box pushed the composer off the bottom edge (the windowed
    // 'no chat input' bug — headless clipped so it looked fine). Absolute
    // position takes it OUT of the flex flow so its position is fixed
    // regardless of content height. afterhours absolute+translate is
    // screen-space (see main_pane at r.x,r.y), so absX/absY are screen
    // coords; a fixed width (not percent) since it has no flex parent now.
    if (absX >= 0.0f && absY >= 0.0f) {
        barCfg = barCfg
                     .with_size(ComponentSize{pixels(paneW), pixels(composerH)})
                     .with_absolute_position()
                     .with_translate(absX, absY)
                     .with_render_layer(6);  // above pane content
    }
    if (capsule) {
        // Afterhours has no Liquid Glass, so this is the reference's
        // own fallback: the header fill at full opacity, a 1pt primary
        // 12% stroke, and the 26pt continuous corner.
        const theme::Color ground = theme::header();
        barCfg.with_custom_background(ground)
                     .with_border(theme::over_opacity(
                                      theme::roles().tab_ink, ground, 0.12),
                                  pixels(1.0f))
                     .with_corner_radius(26.0f)
                     .with_overflow(Overflow::Hidden);
    }
    // IN FLIGHT: dim and lock. Send was already disabled, but the field
    // stayed live, so a reader could keep typing into a composer whose
    // create was already running -- and Enter reached the router (see the
    // guard above). The draft is deliberately KEPT, the way the reference
    // keeps it: this is a lock, not a clear.
    const bool createLocked = targetKickoff && app.kickoffPending;
    if (createLocked) barCfg.with_opacity(0.55f);
    app.lastComposerPaneW = paneW;
    auto bar = div(ctx, mk(parent, 3 + paneIndex * 64), barCfg);

    // The dock's bands, in drawing order. Queue stands above the dock
    // surface on the smoke; shelf, field, hairline and toolbar are the
    // opaque dock itself (3 + 56 + 1 + 6 + 24 + 8 = 98 at rest).
    auto band = [&](int id, float h, theme::Color ground, const char* dbg,
                    bool scroll = false) {
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap));
        if (scroll) cfg.with_overflow(Overflow::Scroll, Axis::Y);
        else cfg.with_overflow(Overflow::Hidden);
        return div(ctx, mk(bar.ent(), id),
            cfg
                .with_custom_background(ground)
                .with_roundness(0.0f)
                .with_debug_name(cname(dbg)));
    };
    auto queueBand = band(10, queueH, theme::Color{0, 0, 0, 0}, "composer_queue",
                          queueH >= 300.0f);
    render_queue(ctx, queueBand.ent(), app, paneIndex, paneW);
    const bool wasFocused = composerFocusedLast_[static_cast<std::size_t>(paneIndex)];
    const theme::Color dockGround = wasFocused
        ? theme::over_opacity(theme::roles().stripe, theme::roles().dock, 0.02)
        : theme::color::to_color(theme::roles().dock);
    const theme::Color fieldGround = wasFocused
        ? theme::over_opacity(theme::roles().stripe, theme::roles().field, 0.02)
        : theme::color::to_color(theme::roles().field);
    const theme::Color clear{0, 0, 0, 0};
    auto shelfBand = band(11, askH + shelfCaptionH + secretH + attachH,
                          capsule ? clear : dockGround, "composer_shelf");
    // No askH gate: render_ask_card is the only writer of askOnScreen
    // and askFocused, so skipping the call once a card leaves left the
    // composer yielding its caret to a card that wasn't there.
    render_ask_card(ctx, shelfBand, app, composerGutter);
    auto captionBand = div(ctx, mk(shelfBand.ent(), 89),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(shelfCaptionH)})
            .with_padding(Padding{.top = pixels(4),
                                  .right = pixels(composerGutter),
                                  .left = pixels(composerGutter)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::FlexStart)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name(cname("composer_caption_band")));
    auto secretBand = div(ctx, mk(shelfBand.ent(), 91),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(secretH)})
            .with_padding(Padding{.top = pixels(5),
                                  .right = pixels(composerGutter),
                                  .left = pixels(composerGutter)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name(cname("composer_secret_band")));
    auto attachBand = div(ctx, mk(shelfBand.ent(), 90),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(attachH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name(cname("composer_attach_band")));
    auto fieldBand = band(12, fieldH, capsule ? clear : fieldGround,
                          "composer_field");
    div(ctx, mk(bar.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(capsule ? 0.0f : 1.0f)})
            .with_custom_background(theme::hairline_on(
                theme::color::to_color(theme::roles().dock)))
            .with_roundness(0.0f)
            .with_debug_name(cname("composer_divider")));
    // Whether Send is really STEER: the agent is running and the backend
    // can interrupt it. Read here because the toolbar budget, the meter
    // row's caption and the send button all turn on it.
    const bool steerMode =
        !targetKickoff && app.should_steer(composerTarget);
    const bool uploadCancelable =
        app.transfer &&
        app.transfer->phase.load() ==
            static_cast<int>(api::UploadPhase::Uploading) &&
        app.transfer->sentBytes.load() < app.transfer->totalBytes.load();
    // A reply this client is streaming can always be stopped, whether
    // or not the conversation's backend has a steer verb. A provider
    // chat has none -- the completions API doesn't offer one -- so
    // steering alone would leave its Stop nowhere on screen.
    const bool streamingHere = !targetKickoff && app.streamActive &&
                               app.streamSessionId == openId;
    const bool toolbarStop = (steerMode || streamingHere) &&
                             !brake.refuses_input && hasContent &&
                             !targetKickoff && composerOwner &&
                             composerOwner->supports_interrupt();
    // THE TOOLBAR BUDGET. Price the chips and actions that will
    // actually draw and choose the richest faces that fit one row
    // (composer_strip.h has the rules). Nothing here can grow the
    // toolbar: the sentence is on the shelf, the first character of a
    // running thread only drops a rung when Stop joins Send, and a
    // pane too narrow for the squeezed row loses chips in a stated
    // order rather than wrapping them under the field.
    const api::Session* tbSession =
        ownPane.openSession ? &*ownPane.openSession : nullptr;
    const api::Session::ServingModel* tbServing =
        tbSession ? &tbSession->model : nullptr;
    const bool tbServingKnown = tbServing && !tbServing->serving.empty();
    std::string tbModelName = hanabi::models::display_name(
        tbServingKnown ? tbServing->serving
                       : (tbServing && !tbServing->requested.empty()
                              ? tbServing->requested
                              : Settings::get().get_default_model()));
    if (targetKickoff && app.modelMenu.request_if_stale(
                             app.client, std::chrono::steady_clock::now())) {
        std::shared_ptr<api::Client> c = app.client;
        app.modelMenu.launched(c, std::async(std::launch::async,
                                             [c] { return c->model_menu(); }));
    }
    if (targetKickoff && Settings::get().get_default_model() == "default") {
        const std::string harness = app.newThreadHarness.empty() ? "native" : app.newThreadHarness;
        const std::string resolved = app.modelMenu.resolved_model(harness, "");
        if (!resolved.empty()) tbModelName = hanabi::models::display_name(resolved);
    }
    std::string tbModelFull = tbModelName;
    // The effort somebody chose, and nothing when nobody did. An existing
    // thread with no pin used to borrow the server's default here, so the
    // chip said "(high)" before a choice and went on saying it after the
    // pin was cleared -- the wire and the backend were clean, and the one
    // surface the reader checks wasn't. A kickoff keeps the stored launch
    // default, because that's what it's about to use; the panel is where
    // "Default (high)" names what an unpinned thread resolves to.
    const std::string tbEffort =
        tbServing && !tbServing->requested_effort.empty()
            ? tbServing->requested_effort
            : targetKickoff ? Settings::get().get_default_effort()
                            : std::string();
    const bool tbFellBack = tbServingKnown && tbServing->fallback;
    if (!tbEffort.empty() || tbFellBack)
        tbModelFull += " (" + tbEffort +
                       (tbFellBack ? (tbEffort.empty() ? "fell back" : ", fell back") : "") + ")";
    const std::string tbModelShort = model::short_model_name(tbModelName);
    // The pane's own toolbar ink, held to its dock. Secondary text is
    // held to the canvas and tab instead, which is how a light thread
    // in a dark window could end up with a light bar and the wrong
    // words on it under a custom palette.
    const theme::Color tbInk = theme::color::to_color(theme::roles().toolbar);
    // One predicate per chip, decided before pricing and read again by
    // drawing below. A chip the reader hid is in neither pass, so the
    // strip can't keep room for it or stack around a ghost; a chip with
    // nothing to say in this conversation was already in neither pass.
    // Nothing here clears the state behind a hidden chip, so the model,
    // the picked node and the rest come back as the reader left them.
    const Settings& tbSettings = Settings::get();
    const bool tbShowSubagents =
        tbSettings.get_chip_subagents() && tbSession &&
        tbSession->summary.sub_agent_count > 0;
    const bool tbShowNodes = tbSettings.get_chip_nodes() && !providerChat;
    const bool tbShowModel = tbSettings.get_chip_model();
    const std::size_t tbSkills =
        tbSettings.get_chip_skills() && tbSession && !providerChat
            ? strip_facts(*tbSession, ownPane.transcriptMutation.revision).skills
            : 0;
    const bool tbShowSkills = tbSkills > 0;
    const bool tbShowChanges = tbSettings.get_chip_changes() && tbSession &&
                               !providerChat &&
                               !changes_for(*tbSession, ownPane.transcriptMutation.revision).empty();
    const bool tbHasPlan = tbSession && tbSession->plan &&
                           !tbSession->plan->steps.empty();
    const bool tbHasGoal = tbSession && tbSession->goal &&
                           tbSession->goal->phase != api::GoalPhase::Cleared;
    const bool tbShowPlan =
        tbSettings.get_chip_plan() && (tbHasPlan || tbHasGoal);
    const std::string launchFolderLabel = [&] {
        for (const auto& f : app.webFolders.folders)
            if (f.id == app.newThreadFolderId) return f.name;
        return std::string("None");
    }();
    const std::string launchNodesLabel =
        app.pendingNodeIds.empty() ? std::string("Nodes\xe2\x80\xa6")
        : app.pendingNodeIds.size() == 1 ? std::string("1 node")
                                         : std::to_string(app.pendingNodeIds.size()) + " nodes";
    const std::string launchModeLabel = app.newThreadBornSensitive ? "Sensitive"
        : app.newThreadSensitiveAsk ? "Ask to switch" : "Standard";
    const bool tbShowFolder = capsule && !app.webFolders.folders.empty();
    const bool tbShowMode = capsule && app.sensitiveGate == AppComponent::Gate::Admitted;
    const std::string launchModelLabel = tbModelName;
    int launchEffortFilled = 0;
    int launchEffortTotal = 0;
    if (capsule) {
        std::string harness = app.newThreadHarness.empty() ? "native" : app.newThreadHarness;
        std::string key = Settings::get().get_default_model();
        if (key == "default") key = app.modelMenu.resolved_model(harness, "");
        std::vector<std::string> efforts;
        std::string effort = Settings::get().get_default_effort();
        if (const auto* row = app.modelMenu.row_for(harness))
            for (const auto& m : row->models)
                if (m.key == key) {
                    efforts = m.efforts;
                    if (effort.empty()) effort = m.effort_default;
                }
        if (efforts.empty())
            for (const auto& l : hanabi::effort::all()) efforts.emplace_back(l.id);
        if (effort.empty()) effort = hanabi::effort::default_id();
        launchEffortTotal = static_cast<int>(efforts.size());
        for (int i = 0; i < launchEffortTotal; ++i)
            if (efforts[static_cast<std::size_t>(i)] == effort) launchEffortFilled = i + 1;
    }
    int64_t tbContextTok = 0;
    int64_t tbContextBudget = 0;
    bool tbContextCounted = false;
    std::string tbContextLabel;
    std::string tbContextPlain;
    if (tbSettings.get_chip_context() && canSend && tbSession && !providerChat) {
        const api::ContextUsage& usage = tbSession->context;
        tbContextCounted = usage.counted();
        // No server reading, no context chip. A chars/4 estimate made
        // every mock and old thread claim "~80 tokens" beside the model,
        // which isn't a context reading at all.
        tbContextTok = tbContextCounted ? usage.used_tokens : 0;
        tbContextBudget = usage.has_denominator()
                              ? usage.budget_tokens
                              : app.configuredContextBudget;
        if (tbContextTok > 0) {
            tbContextLabel = tbContextCounted
                                 ? fmtutil::compact_count(tbContextTok)
                                 : "~" + fmtutil::compact_count(tbContextTok);
            if (tbContextBudget > 0)
                tbContextLabel += " / " + fmtutil::compact_count(tbContextBudget);
            tbContextLabel += " tokens";
            tbContextPlain = tbContextLabel;
            if (usage.stale) tbContextLabel += " \xc2\xb7 stale";
        } else if (tbContextBudget > 0) {
            tbContextLabel = "0 / " + fmtutil::compact_count(tbContextBudget) + " tokens";
            tbContextPlain = tbContextLabel;
        }
    }
    const bool tbShowContext = tbContextTok > 0 || tbContextBudget > 0;
    // A popover needs its chip as an anchor. Hiding the chip, or moving
    // to a conversation that has no such chip, closes a panel a command
    // may have opened rather than leaving a flag for Escape to eat.
    if (ownsPopovers) {
        if (!tbShowNodes) app.nodePopoverOpen = false;
        if (!tbShowModel) app.modelPopoverOpen = false;
        if (!tbShowContext) app.contextPopoverOpen = false;
        if (!tbShowChanges) app.changesPopoverOpen = false;
        if (!tbShowPlan) app.planPopoverOpen = false;
    }
    // A live condition, not a sentence. It isn't priced into the
    // ladder below: "sending" appearing must not shed a noun, and the
    // first character of a draft must not move the dock. Both ride in
    // the room the settled row left.
    const bool tbCaption =
        shelfCaption.empty() &&
        ((app.transfer && app.transfer->phase.load() >= 0 &&
          (app.kickoffPending || app.streamCollecting || app.forkPending)) ||
         inFlight || queued > 0);
    const std::string tbHint =
        std::string(Settings::get().get_send_key() == hanabi::kSendKeyCmdReturn
                        ? "Cmd+Return"
                        : "Enter") +
        (steerMode ? " to steer" : " to send");
    std::vector<model::StripItem> tbChips;
    const auto tbItem = [&](model::StripChip chip, auto widthAt) {
        model::StripItem item;
        item.chip = chip;
        for (int rung = 0; rung < model::kStripRungs; ++rung)
            item.widths[static_cast<std::size_t>(rung)] = widthAt(rung);
        tbChips.push_back(item);
    };
    const auto tbChip = [&](model::StripChip chip, auto labelAt) {
        tbItem(chip, [&](int rung) {
            return strip_chip_w(labelAt(rung)) + 10.0f;
        });
    };
    if (capsule) {
        const auto launchItem = [&](model::StripChip chip, const std::string& label,
                                    bool keepWords = false,
                                    bool effortBars = false) {
            tbItem(chip, [&, label, keepWords, effortBars](int rung) {
                const bool words = rung == 0 ||
                    (keepWords && rung < static_cast<int>(model::StripRung::Squeezed));
                return launch_chip_w(words ? label : std::string(), effortBars) + 6.0f;
            });
        };
        if (tbShowModel) launchItem(model::StripChip::Model, launchModelLabel, true, true);
        if (tbShowFolder) launchItem(model::StripChip::Folder, launchFolderLabel);
        if (tbShowNodes) launchItem(model::StripChip::Nodes, launchNodesLabel);
        if (tbShowMode) launchItem(model::StripChip::Sensitive, launchModeLabel);
        launchItem(model::StripChip::Options, "Options");
    }
    if (tbShowSubagents)
        tbChip(model::StripChip::Subagents, [&](int rung) {
            return sub_agents_chip_label(
                tbSession->summary.sub_agent_count,
                tbSession->summary.sub_agent_running_count,
                model::strip_fit_for_rung(rung));
        });
    if (!capsule && tbShowNodes) {
        const std::size_t n = tbSession ? tbSession->attached_nodes.size()
                                        : (app.pendingNodeId.empty() ? 0 : 1);
        tbChip(model::StripChip::Nodes, [&](int rung) {
            return nodes_chip_label(n, model::strip_fit_for_rung(rung));
        });
    }
    if (!capsule && tbShowModel)
        tbItem(model::StripChip::Model, [&](int rung) {
            if (rung == static_cast<int>(model::StripRung::Squeezed))
                return 24.0f;
            const std::string& text =
                rung < static_cast<int>(model::StripRung::PlainModel)
                    ? tbModelFull
                    : rung == static_cast<int>(model::StripRung::ShortModel)
                          ? tbModelShort
                          : tbModelName;
            return theme::text_px(text, theme::type::STRIP_LABEL) +
                   afterhours::ui::kTextInset;
        });
    if (tbSession && !providerChat)
        // Layers is a glyph at every width, the way both screenshots
        // draw it. Its words were the widest thing on the right and
        // they bought nothing the tooltip and the popover don't say.
        tbItem(model::StripChip::Layers, [](int) {
            return 4.0f + strip_chip_w(std::string());
        });
    if (tbShowContext && tbContextBudget > 0)
        tbItem(model::StripChip::ContextBar, [](int) { return 53.0f; });  // 5 gap + the 48 track
    if (tbShowContext)
        tbItem(model::StripChip::ContextLabel, [&](int rung) {
            // The stale marker goes before any noun does -- it's in
            // the popover, and "387k / 786k tokens · stale" was what
            // turned a wide pane's "2 nodes ... 2 skills 12 files"
            // into bare counts with 99pt left empty. The figure itself
            // leaves at bare counts when the meter still says it; with
            // no meter, the figure is the reading.
            if (tbContextBudget > 0 &&
                rung >= static_cast<int>(model::StripRung::BareCounts))
                return 0.0f;
            return numeric_text::width(rung == 0 ? tbContextLabel : tbContextPlain,
                                       theme::type::STRIP_LABEL_PT) +
                   10.0f + (tbContextBudget > 0 ? 0.0f : 5.0f);
        });
    if (!app.chatSelection.empty())
        tbChip(model::StripChip::AddSelection, [](int rung) {
            return rung < static_cast<int>(model::StripRung::PlainModel)
                       ? std::string("Add to chat")
                       : std::string();
        });
    if (const std::string sel = hanabi::text_select::selected_text();
        !sel.empty())
        tbItem(model::StripChip::Selected, [&](int) {
            return numeric_text::width(std::to_string(sel.size()) + " selected",
                                       theme::type::STRIP_LABEL_PT) +
                   15.0f;
        });
    if (tbShowSkills) {
        const std::size_t skills = tbSkills;
        tbChip(model::StripChip::Skills, [&](int rung) {
            return skills_chip_label(skills, model::strip_fit_for_rung(rung));
        });
    }
    if (!capsule && targetKickoff && app.sensitiveGate == AppComponent::Gate::Admitted)
        tbChip(model::StripChip::Sensitive, [&](int rung) {
            if (rung >= static_cast<int>(model::StripRung::PlainModel))
                return std::string();
            return std::string(app.newThreadBornSensitive
                                   ? "Sensitive: start"
                                   : app.newThreadSensitiveAsk
                                         ? "Sensitive: may ask"
                                         : "Sensitive: off");
        });
    if (tbShowChanges) {
        const auto sum = api::changes::summary(changes_for(*tbSession, ownPane.transcriptMutation.revision));
        tbChip(model::StripChip::Changes, [&](int rung) {
            return api::changes::chip_label(
                sum, rung <= static_cast<int>(model::StripRung::ChipGlyphs));
        });
    }
    if (tbShowPlan) {
        const std::string planText =
            tbHasPlan ? tbSession->plan->chip_label() : std::string("Goal");
        tbChip(model::StripChip::Plan, [&](int rung) {
            // "2 of 5" is already bare; a finished plan's outcome
            // word is what the squeezed rung sheds.
            return rung == static_cast<int>(model::StripRung::Squeezed) &&
                           planText.find(" of ") == std::string::npos
                       ? std::string()
                       : planText;
        });
    }
    const float tbActionSide = capsule ? 26.0f : 24.0f;
    // A provider chat has no paperclip, but Send keeps the margin it
    // always carries, so the zero stands where attach would have and
    // the gap after it still counts.
    std::vector<float> tbActions =
        providerChat ? std::vector<float>{0.0f} : std::vector<float>{tbActionSide};  // attach
    if (uploadCancelable) tbActions.push_back(tbActionSide);
    if (toolbarStop) tbActions.push_back(tbActionSide);
    tbActions.push_back(tbActionSide);  // Send, always
    const model::StripPlan stripPlan = model::settle_strip(
        capsule ? std::max(0.0f, paneW - 4.0f) : paneW, tbChips, tbActions,
        toolbarRung_[static_cast<std::size_t>(paneIndex)]);
    toolbarRung_[static_cast<std::size_t>(paneIndex)] = stripPlan.rung;
    dockExtra_[static_cast<std::size_t>(paneIndex)] = shelfCaptionH + secretH;
    auto toolbarBand = band(13, capsule ? 46.0f : 38.0f,
                            capsule ? clear : dockGround, "composer_toolbar");

    // One row, 14 in on both sides where the pane can afford it, 6
    // below the hairline and 8 above the bottom: chips at the left in
    // the reference's order, a live condition in whatever room is
    // left, then paperclip, layers and the circular Send or Stop.
    // Nothing in here wraps, so the gutter lives on this row rather
    // than the bar and the hairline above still spans the pane.
    const float tbLeftover = std::max(
        0.0f, stripPlan.room - stripPlan.chips_w - stripPlan.actions_w - 6.0f);
    // The hint takes that room whole or not at all: a truncated
    // "Enter to st..." teaches nothing.
    const bool tbHintFits =
        !tbCaption && shelfCaption.empty() && hasText &&
        composerState.heldSecrets.empty() &&
        tbLeftover >= theme::text_px(tbHint, theme::type::STRIP_LABEL) +
                          afterhours::ui::kTextInset + 10.0f;
    const float tbCaptionW = (tbCaption || tbHintFits) ? tbLeftover : 0.0f;
    auto meta = div(ctx, mk(toolbarBand.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(capsule ? 26.0f : 24.0f)})
            .with_margin(Margin{.top = pixels(capsule ? 10.0f : 6.0f)})
            .with_padding(Padding{.right = pixels(capsule ? 12.0f : stripPlan.gutter),
                                  .left = pixels(capsule ? 20.0f : stripPlan.gutter)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::SpaceBetween)
            .with_overflow(Overflow::Hidden)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(cname("composer_meta")));
    auto leftMeta = div(ctx, mk(meta.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{children(), pixels(capsule ? 26.0f : 24.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(cname("composer_leftmeta")));
    // The live condition's own box, so it can take exactly the room
    // the settled row left it and no more.
    auto captionMeta = div(ctx, mk(meta.ent(), 4),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(tbCaptionW), pixels(24.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(cname("composer_captionmeta")));
    auto rightMeta = div(ctx, mk(meta.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{children(), pixels(capsule ? 26.0f : 24.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexStart)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(cname("composer_rightmeta")));

    // afterhours draws a widget's label at a HARD-CODED 5px inset from the
    // widget's own rect — `Vector2Type margin_px{5.f, 5.f}` inside
    // rendering.h's draw_text_in_rect — and `with_padding` never reaches
    // it: padding sizes and positions the BOX, the words stay at +5. A
    // children()-sized widget with a label and no child elements has
    // nothing to sum, either, so it cannot measure itself from its text.
    //
    // So every text run in this row is measured and sized by hand, and
    // every gap between runs is stated NET of the inset the library will
    // not let us set. kLabelInset is that constant, named so the arithmetic
    // below reads as arithmetic rather than as magic numbers -- and since
    // upstream cc26cbc it IS the library's own name (ui::kTextInset), so
    // the two cannot drift. See afterhours_gaps.md #91.
    constexpr float kLabelInset = afterhours::ui::kTextInset;
    const auto run_box = [](const std::string& s, float trailing) {
        return theme::text_px(s, theme::type::STRIP_LABEL) + kLabelInset + trailing;
    };

    // The model, as PLAIN TEXT rather than a pill.
    //
    // This looked like losing an affordance and is not. The reference app's
    // `modelLabel` is a `Button` with `.buttonStyle(.plain)` around a bare
    // `Text` — clickable, opens the harness popover, and carries a comment
    // saying the chevron was REMOVED on purpose: "nothing else in this
    // strip carries one, so the one chevron read as the only control in a
    // row of labels rather than as an affordance". The pill treatment in
    // this strip belongs to the toggles on the right; a bordered capsule
    // here said "toggle" about a thing that opens a list. It still opens
    // the same popover on the same click and still answers to
    // `composer_model`, so every scripted test reaches it unchanged.
    //
    // No trailing room in the box: the effort run butts straight onto it,
    // and its own 5px inset is the word space between them.
    // The strip in the reference's order (ComposerControlStrip.controlStrip):
    // sub-agents (when there are any), nodes, model, context, skills
    // (when any loaded), plan (when there is one); glyph + count each,
    // units shed by width (strip_fit). The nodes chip used to hide under
    // 560 and the plan chip sat at the right; both were the old strip.
    const StripFit fit = model::strip_fit_for_rung(stripPlan.rung);
    const bool tbSqueezed =
        stripPlan.rung == static_cast<int>(model::StripRung::Squeezed);
    const bool tbPlainOrBelow =
        stripPlan.rung >= static_cast<int>(model::StripRung::PlainModel);
    const api::Session* stripSession =
        ownPane.openSession ? &*ownPane.openSession : nullptr;

    if (capsule) {
        if (app.escape == EscapeIntent::CloseLaunchPicker) {
            app.folderPopoverOpen = false;
            app.optionsPopoverOpen = false;
            app.newChatSpacePickerOpen = false;
        }
        const bool words = stripPlan.rung == 0;
        const bool modelWords = !tbSqueezed;
        const auto launch_chip = [&](int id, const std::string& label,
                                     const char* icon, const std::string& dbg,
                                     const std::string& spoken, bool keepWords = false,
                                     int filled = 0, int total = 0) {
            const std::string shown = (keepWords && modelWords) || words ? label : std::string();
            auto chip = button(ctx, mk(leftMeta.ent(), id),
                launch_chip_cfg(shown, icon, theme::text_primary(), cname(dbg.c_str()),
                                filled, total));
            if (!shown.empty()) {
                auto text = div(ctx, mk(chip.ent(), 91),
                    ComponentConfig{}
                        .with_size(ComponentSize{
                            pixels(std::ceil(numeric_text::width(shown, theme::type::CHROME_BODY_PT, false, theme::type::EMPHASIS))),
                            pixels(26)})
                        .with_margin(Margin{.left = pixels(26)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg().with_roundness(0.0f)
                        .with_debug_name("launch_chip_label"));
                numeric_text::render(ctx, text.ent(), shown, 26.0f,
                                     theme::text_primary(), theme::type::CHROME_BODY_PT,
                                     false, theme::type::EMPHASIS);
            }
            hanabi::a11y::set_name(chip.ent(), spoken);
            return chip;
        };
        if (tbShowModel && stripPlan.draws(model::StripChip::Model)) {
            auto chip = launch_chip(1, launchModelLabel, "cpu", "composer_model",
                                    "Model: " + launchModelLabel, true,
                                    launchEffortFilled, launchEffortTotal);
            if (chip) {
                app.modelPopoverOpen = !app.modelPopoverOpen;
                app.composerPopoverPane = paneIndex;
            }
            if (app.escape == EscapeIntent::CloseModelPicker) app.modelPopoverOpen = false;
            if (ownsPopovers) render_model_popover(ctx, parent, app, chip.ent(), ownPane);
        }
        if (tbShowFolder && stripPlan.draws(model::StripChip::Folder)) {
            auto chip = launch_chip(26, launchFolderLabel, "folder_grid", "composer_folder",
                                    "Folder: " + launchFolderLabel);
            if (chip) {
                app.folderPopoverOpen = !app.folderPopoverOpen;
                app.composerPopoverPane = paneIndex;
            }
            if (ownsPopovers) render_folder_popover(ctx, parent, app, chip.ent());
        }
        if (tbShowNodes && stripPlan.draws(model::StripChip::Nodes)) {
            auto chip = launch_chip(22, launchNodesLabel, "node", "composer_nodes",
                                    "Nodes: " + launchNodesLabel);
            if (chip) {
                app.nodePopoverOpen = !app.nodePopoverOpen;
                app.composerPopoverPane = paneIndex;
                if (app.nodePopoverOpen && !app.nodeRosterFuture.valid()) {
                    app.nodeRosterLoaded = false;
                    std::shared_ptr<api::Client> c = app.client;
                    app.nodeRosterFuture = std::async(
                        std::launch::async, [c] { return c->list_nodes(); });
                }
            }
            if (app.escape == EscapeIntent::CloseNodePicker) app.nodePopoverOpen = false;
            if (ownsPopovers) render_node_popover(ctx, parent, app, chip.ent(), nullptr);
        }
        if (tbShowMode && stripPlan.draws(model::StripChip::Sensitive)) {
            auto chip = launch_chip(24, launchModeLabel, "hand", "composer_sensitive",
                                    "Mode: " + launchModeLabel);
            if (chip) {
                if (app.newThreadBornSensitive) {
                    app.newThreadBornSensitive = false;
                    app.newThreadSensitiveAsk = false;
                } else if (app.newThreadSensitiveAsk) {
                    app.newThreadBornSensitive = true;
                    app.newThreadSensitiveAsk = false;
                } else {
                    app.newThreadSensitiveAsk = true;
                }
            }
        }
        if (stripPlan.draws(model::StripChip::Options)) {
            auto chip = launch_chip(27, "Options", "sliders", "composer_options", "Options");
            if (chip) {
                app.optionsPopoverOpen = !app.optionsPopoverOpen;
                app.composerPopoverPane = paneIndex;
            }
            if (ownsPopovers) render_options_popover(ctx, parent, app, chip.ent());
        }
    }
    if (tbShowSubagents && stripPlan.draws(model::StripChip::Subagents)) {
        const int total = stripSession->summary.sub_agent_count;
        const int running = stripSession->summary.sub_agent_running_count;
        const std::string label = sub_agents_chip_label(total, running, fit);
        // the reference tints the face with the running group's accent while a
        // child runs, the muted ink otherwise (SubAgentChip.faceColor).
        const theme::Color tint =
            running > 0 ? theme::accent() : tbInk;
        auto subChip = button(ctx, mk(leftMeta.ent(), 21),
            strip_chip_cfg(label, "subagents", tint, cname("composer_subagents")));
        strip_chip_label(ctx, subChip.ent(), label, tint);
        // The roster lands beside the conversation rather than over it:
        // the lanes are what the reader is about to talk about in there.
        if (subChip) {
            app.focusedPane = paneIndex;
            app.requestSplitOpen = model::surface_tab_id(
                model::Surface::Subagents, stripSession->summary.id);
            app.view = SmartView::Chat;
        }
    }
    if (!capsule && tbShowNodes && stripPlan.draws(model::StripChip::Nodes)) {
        std::size_t n = 0;
        if (stripSession) n = stripSession->attached_nodes.size();
        else if (!app.pendingNodeId.empty()) n = 1;
        const std::string nodeText = nodes_chip_label(n, fit);
        auto nodeChip = button(ctx, mk(leftMeta.ent(), 22),
            strip_chip_cfg(nodeText, "node", tbInk,
                           cname("composer_nodes")));
        strip_chip_label(ctx, nodeChip.ent(), nodeText, tbInk);
        if (nodeChip) {
            app.nodePopoverOpen = !app.nodePopoverOpen;
            app.composerPopoverPane = paneIndex;
            if (app.nodePopoverOpen && !app.nodeRosterFuture.valid()) {
                app.nodeRosterLoaded = false;
                std::shared_ptr<api::Client> c = app.client;
                app.nodeRosterFuture = std::async(
                    std::launch::async, [c] { return c->list_nodes(); });
            }
        }
        if (app.escape == EscapeIntent::CloseNodePicker)
            app.nodePopoverOpen = false;
        if (ownsPopovers)
            render_node_popover(ctx, parent, app, nodeChip.ent(), stripSession);
    }
    if (!capsule && tbShowModel && stripPlan.draws(model::StripChip::Model)) {
        // ONE chip, the reference's: the session's model, with its effort
        // pin in parentheses when it has one (ChipSegments: name + effort).
        // No session yet (kickoff): the Settings default for new tasks is
        // what the next conversation will start with, so that is the name
        // shown, and the panel writes the standing choice.
        // The chip names what RUNS (priced above, so the budget and
        // the paint read one spelling). The ladder sheds its detail,
        // then shortens it, and the squeezed rung sheds the name for
        // a glyph rather than squeezing words into room they don't have.
        const std::string modelText =
            stripPlan.rung < static_cast<int>(model::StripRung::PlainModel)
                ? tbModelFull
                : stripPlan.rung ==
                          static_cast<int>(model::StripRung::ShortModel)
                      ? tbModelShort
                      : tbModelName;
        const theme::Color modelTint =
            tbFellBack ? theme::status_review() : tbInk;
        auto modelChip = button(ctx, mk(leftMeta.ent(), 1),
            tbSqueezed
                ? strip_chip_cfg("", "cpu", modelTint, cname("composer_model"))
                      .with_margin(Margin{})
                : ComponentConfig{}
                      .with_label(modelText)
                      .with_size(ComponentSize{
                          pixels(run_box(modelText, 0.0f)), pixels(24)})
                      .with_transparent_bg()
                      .with_custom_hover_bg(theme::hover_over(
                          theme::color::to_color(theme::roles().dock)))
                      .with_custom_text_color(modelTint)
                      .with_font_size(theme::type::STRIP_LABEL)
                      .with_cursor(afterhours::ui::CursorType::Pointer)
                      .with_alignment(TextAlignment::Left)
                      .with_click_activation(ClickActivationMode::Press)
                      .with_debug_name(cname("composer_model")));
        if (tbSqueezed) hanabi::a11y::set_name(modelChip.ent(), "Model");
        if (modelChip) {
            app.modelPopoverOpen = !app.modelPopoverOpen;
            app.composerPopoverPane = paneIndex;
        }
        if (app.escape == EscapeIntent::CloseModelPicker)
            app.modelPopoverOpen = false;
        if (ownsPopovers)
            render_model_popover(ctx, parent, app, modelChip.ent(), ownPane);
    }

    if (!providerChat) {
        // the reference's strip has no attach button: files arrive by drop and
        // paste, which hanabi also takes (AttachmentIntakeSystem). The
        // button stays because it is the one pointer path to the file
        // picker -- as a bare glyph at the strip's right, where the reference
        // keeps its own optional controls, rather than a worded pill.
        auto attachButton = button(ctx, mk(rightMeta.ent(), 1),
            ComponentConfig{}
                .with_label("")
                .with_size(ComponentSize{
                    pixels(capsule ? 26.0f : 24.0f), pixels(capsule ? 26.0f : 24.0f)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(dockGround))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_on_draw_fg([tbInk](RectangleType rr) {
                    hanabi::icons::draw_at("paperclip",
                                           rr.x + rr.width * 0.5f,
                                           rr.y + rr.height * 0.5f, 13.0f,
                                           tbInk);
                })
                .with_debug_name(cname("composer_attach")));
        hanabi::a11y::set_name(attachButton.ent(), "Attach files");
        if (attachButton) native_pick_attachments();
        if (uploadCancelable) {
            // A 24 icon, like every other dock action. The old 92
            // worded pill was wider than a whole narrow pane's room,
            // and the caption beside it already says what's uploading.
            auto cancel = button(ctx, mk(rightMeta.ent(), 4),
                ComponentConfig{}
                    .with_label("")
                    .with_size(ComponentSize{pixels(24), pixels(24)})
                    .with_margin(Margin{.left = pixels(6)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(dockGround))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_on_draw_fg([tbInk](RectangleType rr) {
                        hanabi::icons::draw_at("close",
                                               rr.x + rr.width * 0.5f,
                                               rr.y + rr.height * 0.5f,
                                               12.0f,
                                               tbInk);
                    })
                    .with_debug_name(cname("composer_upload_cancel")));
            hanabi::a11y::set_name(cancel.ent(), "Cancel upload");
            if (cancel) app.transfer->cancel.store(true);
        }
    }

    if (ownPane.openSession && !providerChat &&
        stripPlan.draws(model::StripChip::Layers)) {
        // the reference draws its disclosure chips (Tools / Thinking /
        // Deliveries) only behind a preference and the reference has
        // them off; hanabi's tool-fold control has no such preference
        // yet and five scripts drive it, so it stays -- in the chip
        // face the rest of the strip wears, not the old outlined pill.
        // It stays a glyph at every width and leaves only where a
        // pane can't hold the actions themselves.
        const hanabi::fold::Mode currentFold = fold_mode();
        auto foldChip = button(ctx, mk(rightMeta.ent(), 3),
            strip_chip_cfg(std::string(), "layers", tbInk,
                           cname("composer_fold"),
                           afterhours::colors::FontWeight::Medium)
                .with_margin(Margin{.left = pixels(4), .right = pixels(0)}));
        hanabi::a11y::set_name(foldChip.ent(),
                               "Tools: " + hanabi::fold::chip_label(currentFold));
        if (foldChip) {
            app.foldPopoverOpen = !app.foldPopoverOpen;
            app.composerPopoverPane = paneIndex;
        }
        if (app.escape == EscapeIntent::CloseFoldPicker)
            app.foldPopoverOpen = false;
        if (ownsPopovers)
            render_fold_popover(ctx, parent, app, foldChip.ent(), currentFold);
    }
    std::string caption;
    if (!shelfCaption.empty()) {
        // The shelf has the sentence; the row doesn't also say it.
    } else if (app.transfer && app.transfer->phase.load() >= 0 &&
             (app.kickoffPending || app.streamCollecting || app.forkPending)) {
        const auto phase = static_cast<api::UploadPhase>(
            app.transfer->phase.load());
        const std::uint64_t sent = app.transfer->sentBytes.load();
        const std::uint64_t total = app.transfer->totalBytes.load();
        if (phase == api::UploadPhase::Preparing)
            caption = "Preparing attachments…";
        else if (phase == api::UploadPhase::Processing)
            caption = "Upload complete · waiting for the server…";
        else if (total > 0)
            caption = "Uploading " + std::to_string((sent * 100) / total) + "%";
        else
            caption = "Uploading…";
    } else if ((sending || working) && queued > 0)
        caption = std::string(working ? "working\xe2\x80\xa6  \xc2\xb7  "
                                      : "sending\xe2\x80\xa6  \xc2\xb7  ") +
                  std::to_string(queued) + " queued";
    else if (working)
        caption = "working\xe2\x80\xa6";
    else if (sending)
        caption = "sending\xe2\x80\xa6";
    else if (queued > 0)
        caption = std::to_string(queued) + " queued";
    else if (hasText) {
        // Discoverability: when there's text to send and we're idle,
        // tell the user which key sends. The hint names the key that
        // is CONFIGURED, and it draws only where the settled row left
        // it a whole line, so it can never move the dock.
        if (tbHintFits) caption = tbHint;
    }
    // Conversation size against the budget that will compact it. The
    // numerator is the provider's own count when the backend reports one
    // and a chars/4 estimate otherwise, and only the estimate wears a "~".
    // The denominator is the session's compaction budget, or the declared
    // one for a backend that reports none; with neither, the bar is absent
    // rather than filled to something invented.
    if (tbShowContext) {
        const api::ContextUsage& usage = ownPane.openSession->context;
        const bool counted = tbContextCounted;
        const int64_t tok = tbContextTok;
        const int64_t budget = tbContextBudget;
        if (tok > 0 || budget > 0) {
            const std::string& label =
                stripPlan.rung == 0 ? tbContextLabel : tbContextPlain;
            // The reference app's order, left to right: the track first, then the
            // figure. Measured on the reference: the track is 48x5 at
            // x=441..489 — 10px after the model label — and the figure
            // starts 4px later at x=493. Its `contextMeter` is a 48x5
            // `Capsule` in an `HStack(spacing: 4)`, and the 10 is the
            // strip's own `StripMetrics.spacing`.
            if (budget > 0 && stripPlan.draws(model::StripChip::ContextBar)) {
                const float frac =
                    std::min(1.0f, static_cast<float>(tok) /
                                       static_cast<float>(budget));
                // The meter is the popover's anchor (the reference's
                // ContextPopover hangs off it): a press opens the context
                // popover; the bar keeps its 48x5 paint.
                const theme::Color track = theme::over_opacity(
                    theme::roles().toolbar, dockGround, 0.22);
                auto meter = button(ctx, mk(leftMeta.ent(), 13),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(48), pixels(5)})
                        // 10 from the text that precedes it — the reference app's
                        // `StripMetrics.spacing` — less the 5 the effort
                        // run's box already carries past its last glyph.
                        .with_margin(Margin{.left = pixels(5)})
                        .with_custom_background(track)
                        .with_custom_hover_bg(track)
                        .with_roundness(0.5f)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_on_draw_fg([frac, track](RectangleType rr) {
                            float w = rr.width * frac;
                            if (w < 2.0f) w = 2.0f;
                            afterhours::draw_rectangle_rounded(
                                RectangleType{rr.x, rr.y, w, rr.height},
                                0.5f, 6,
                                theme::over(theme::accent(), track));
                        })
                        .with_debug_name(cname("composer_meter")));
                hanabi::a11y::set_name(meter.ent(), "Context: " + tbContextLabel);
                if (meter) {
                    app.contextPopoverOpen = !app.contextPopoverOpen;
                    app.contextDetailsExpanded = false;
                    app.composerPopoverPane = paneIndex;
                    app.contextPopoverSession = ownPane.selectedId;
                }
                // The popover belongs to the conversation it opened on:
                // the pane showing another one closes it (measured: left
                // open across a tab switch, the next meter press toggled
                // it OFF instead of on).
                if (app.contextPopoverOpen && ownsPopovers &&
                    app.contextPopoverSession != ownPane.selectedId)
                    app.contextPopoverOpen = false;
                if (app.escape == EscapeIntent::CloseContextPopover)
                    app.contextPopoverOpen = false;
                if (ownsPopovers)
                    render_context_popover(ctx, parent, app, meter.ent(), ownPane, usage,
                                           tok, budget, counted);
            }
            if (stripPlan.draws(model::StripChip::ContextLabel) &&
                (budget <= 0 ||
                 stripPlan.rung < static_cast<int>(model::StripRung::BareCounts)))
            {
                auto size = div(
                    ctx, mk(leftMeta.ent(), 12),
                    ComponentConfig{}
                        .with_size(ComponentSize{
                            pixels(numeric_text::width(
                                       label, theme::type::STRIP_LABEL_PT) +
                                   2.0f * kLabelInset),
                            pixels(16)})
                        .with_margin(Margin{.left = pixels(budget > 0 ? 0 : 5)})
                        .with_padding(Padding{.left = pixels(kLabelInset)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_debug_name(cname("composer_size")));
                hanabi::a11y::set_name(size.ent(), label);
                numeric_text::render(ctx, size.ent(), label, 16.0f,
                                     tbInk,
                                     theme::type::STRIP_LABEL_PT);
            }
            } else if (ownsPopovers) {
                app.contextPopoverOpen = false;
            }
    }

    // The shelf sentence, wrapped where it stands. Its dismiss and
    // Retry ride beside the words rather than under them, and the
    // whole sentence stays the accessible name even where a narrow
    // pane breaks it over two lines.
    if (AppComponent::halt_log_on() && app.captionLogArm.count(openId))
        std::fprintf(stderr, "[halt] status_div pane=%d built=%d caption='%s'\n",
                     composerTarget.pane_index,
                     shelfCaption.empty() && caption.empty() ? 0 : 1,
                     shelfCaption.empty() ? caption.c_str() : shelfCaption.c_str());
    if (!shelfLines.empty()) {
        auto words = div(
            ctx, mk(captionBand.ent(), 11),
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(shelfTextW),
                    pixels(static_cast<float>(shelfLines.size()) * 16.0f)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_status")));
        hanabi::a11y::set_name(words.ent(), shelfCaption);
        for (std::size_t i = 0; i < shelfLines.size(); ++i) {
            auto line = div(
                ctx, mk(words.ent(), static_cast<int>(i) + 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(shelfTextW), pixels(16)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("composer_status_line"));
            numeric_text::render(ctx, line.ent(), shelfLines[i], 16.0f,
                                 tbInk, shelfCaptionPt);
        }
    }
    // DISMISS. It clears exactly the slot that is showing, so the next
    // notice takes the shelf rather than everything vanishing at once.
    // Only a notice gets one: the live conditions in the row are
    // conditions, and dismissing one would only hide it until the next
    // frame put it back.
    if (noticeHere && shelfCaption == notices.visible()) {
        auto dismiss = button(ctx, mk(captionBand.ent(), 20),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(16), pixels(16)})
                .with_margin(Margin{.left = pixels(4)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(dockGround))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "close", "\xc3\x97", tbInk, 11.0f))
                .with_debug_name(cname("composer_notice_dismiss")));
        hanabi::a11y::set_name(dismiss.ent(), "Dismiss this notice");
        if (dismiss) app.requestComposerNoticeDismiss = true;
    }
    // RETRY. Offered only for a failure the server stated, because a
    // repeat of an unknown fate is how a reader ends up with two
    // conversations (api/create_outcome.h). It does not carry its own
    // copy of the send: it presses the composer's own Send, one frame
    // later, so there is one submit path.
    if (restoreHere && app.composerRestore.offerRetry) {
        const std::string retryText = "Retry";
        auto retry = button(ctx, mk(captionBand.ent(), 21),
            ComponentConfig{}
                .with_label(retryText)
                .with_size(ComponentSize{
                    pixels(theme::text_px(retryText,
                                          theme::type::chrome_points(12.0f),
                                          theme::type::EMPHASIS) +
                           kLabelInset + 6.0f),
                    pixels(16)})
                .with_margin(Margin{.left = pixels(10)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(dockGround))
                .with_custom_text_color(theme::accent())
                .with_font_size(theme::type::chrome_points(12.0f))
                .with_font_weight(theme::type::EMPHASIS)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name(cname("composer_retry")));
        if (retry) app.requestComposerRetry = true;
    }
    // What's happening, or which key sends, in the room the row left.
    if (!caption.empty() && tbCaptionW > 18.0f) {
        const float captionTextW = std::min(
            numeric_text::width(caption, theme::type::STRIP_LABEL_PT) +
                kLabelInset,
            std::max(0.0f, tbCaptionW - 10.0f));
        auto captionRow = div(
            ctx, mk(captionMeta.ent(), 11),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(captionTextW), pixels(16)})
                .with_margin(Margin{.left = pixels(10)})
                .with_padding(Padding{.left = pixels(kLabelInset)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_live_status")));
        hanabi::a11y::set_name(captionRow.ent(), caption);
        numeric_text::render(
            ctx, captionRow.ent(), caption, 16.0f, tbInk,
            theme::type::STRIP_LABEL_PT, false,
            afterhours::colors::FontWeight::Regular,
            std::max(0.0f, captionTextW - kLabelInset));
    }
    // Add the selection to the chat (iss-xxxx): it goes into THIS
    // composer's draft -- fenced when it is code, quoted when it is prose
    // -- after whatever was typed, and the selection is spent. The press
    // on the chip is itself a press outside the text, which drops the
    // selection before the chip's activation lands a frame or two later
    // (text_select::end_frame), so the chip stays a few frames on the
    // copy taken while the selection stood.
    if (hanabi::text_select::selected_text().empty() && app.chatSelectionGrace > 0 &&
        --app.chatSelectionGrace == 0)
        app.chatSelection.clear();
    if (!app.chatSelection.empty() &&
        stripPlan.draws(model::StripChip::AddSelection)) {
        auto add = button(ctx, mk(leftMeta.ent(), 15),
            strip_chip_cfg(tbPlainOrBelow ? "" : "Add to chat", "chat_bubbles", tbInk,
                           cname("composer_add_selection")));
        strip_chip_label(ctx, add.ent(),
                         tbPlainOrBelow ? "" : "Add to chat",
                         tbInk);
        hanabi::a11y::set_name(add.ent(), "Add the selected text to this message");
        if (add) {
            replyDraft = hanabi::selection_quote::appended(replyDraft, app.chatSelection);
            api::disk_cache::save_draft(persistedDraftKey, replyDraft);
            composerState.persistedReplyDraft = replyDraft;
            hanabi::text_select::clear();
            app.chatSelection.clear();
            app.refocusComposer = true;
        }
    }

    // A live selection says how much is on the clipboard's doorstep. It
    // also confirms the selection exists at all: the band is drawn behind
    // text and easy to miss on a short run.
    if (const std::string sel = hanabi::text_select::selected_text();
        !sel.empty() && stripPlan.draws(model::StripChip::Selected)) {
        const std::string selected = std::to_string(sel.size()) + " selected";
        auto selectedRow = div(
            ctx, mk(leftMeta.ent(), 14),
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(numeric_text::width(selected,
                                               theme::type::STRIP_LABEL_PT) +
                           kLabelInset),
                    pixels(16)})
                .with_margin(Margin{.left = pixels(10)})
                .with_padding(Padding{.left = pixels(kLabelInset)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_selected")));
        hanabi::a11y::set_name(selectedRow.ent(), selected);
        numeric_text::render(ctx, selectedRow.ent(), selected, 16.0f,
                             tbInk,
                             theme::type::STRIP_LABEL_PT);
        if (sel != app.chatSelection) app.chatSelection = sel;
        app.chatSelectionGrace = 4;
    }

    // The secret chip. It says what was kept out and what removing it
    // does, and it doesn't offer to send the key or store it anywhere:
    // putting a key somewhere an agent can use it without it entering
    // history is server work, and a button that pretended otherwise
    // would be the dangerous kind of helpful.
    if (!composerState.heldSecrets.empty()) {
        const std::size_t held = composerState.heldSecrets.size();
        const std::string label =
            (held == 1 ? composerState.heldSecrets.front()
                       : std::to_string(held) + " secrets") +
            " kept out of this message";
        const theme::Color chipGround =
            theme::over_opacity(theme::warning(), dockGround, 0.16);
        const float contentW =
            std::max(0.0f, paneW - composerGutter * 2.0f);
        const float chipW = std::min(
            contentW, 64.0f + std::ceil(theme::text_px(label, theme::type::SM)) +
                          2.0f * afterhours::ui::kTextInset);
        auto chip = div(ctx, mk(secretBand.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(chipW), pixels(30)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(4), .left = pixels(8)})
                .with_custom_background(chipGround)
                .with_border(theme::hairline_on(chipGround), pixels(1.0f))
                .with_roundness(0.3f)
                .with_debug_name(cname("composer_secret_chip")));
        div(ctx, mk(chip.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(16), pixels(20)})
                .with_margin(Margin{.right = pixels(4)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    hanabi::icons::draw_at("blocked", r.x + r.width * 0.5f,
                                           r.y + r.height * 0.5f, 13.0f,
                                           theme::warning());
                })
                .with_debug_name("composer_secret_icon"));
        div(ctx, mk(chip.ent(), 2),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(std::max(0.0f, chipW - 64.0f)),
                                         pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_secret_label")));
        hanabi::a11y::set_name(
            chip.ent(),
            label + ". Send is blocked until you remove this chip.");
        auto x = button(ctx, mk(chip.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(hanabi::control::kComfortableHitTarget),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_custom_background(chipGround)
                .with_custom_hover_bg(theme::hover_over(chipGround))
                .with_custom_text_color(theme::text_primary())
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.3f)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "close", "\xc3\x97", theme::text_primary(), 12.0f))
                .with_debug_name(cname("composer_secret_remove")));
        hanabi::a11y::set_name(x.ent(), "Remove the secret chip");
        if (x) composerState.heldSecrets.clear();
        if (contentW - chipW > 120.0f)
            div(ctx, mk(secretBand.ent(), 2),
                ComponentConfig{}
                    .with_label("Send is blocked. Remove the chip to send the rest.")
                    .with_size(ComponentSize{pixels(contentW - chipW - 10.0f),
                                             pixels(20)})
                    .with_margin(Margin{.left = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_text_color(tbInk)
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(cname("composer_secret_note")));
    }

    const auto& attachmentState = staged_state(composerTarget);
    if (attachmentState.attachments.empty() ||
        composerH + 0.5f >=
            composer_base_h() + attachmentState.attachmentLayoutHeight)
        render_attachments(ctx, attachBand.ent(), app, composerGutter,
                           composerTarget, cname("composer_attachments"),
                           paneW);

    // The reference app's input is an OUTLINED box on the window colour, with a 19px
    // circular send button 9px to its right. Measured on the reference: the
    // box is x=357..1072 (716 wide) and y=884..930, and the send disc is
    // x=1082..1100 centred on the box's mid-line. 716 is exactly what the
    // gutter above leaves once the disc and its gap are taken off, so the
    // width is arithmetic rather than a second constant to keep in step.
    //
    // NOTE (afterhours_gaps.md #65, and #64 below it): text_input's font
    // size is derived from the field height unless set explicitly (a 45px
    // field would render 22.5px text) -- supported, and stated where this
    // box needs it. What is NOT settable is the inner PADDING, derived
    // from the height with no
    // override at all — at 45px that is a 15.75px left inset the caller
    // cannot change. So the field is given an explicit font size, and the
    // padding is what the widget decides.
    const float kSendDia = capsule ? 26.0f : 24.0f;
    const float sendW = kSendDia;
    const float sendH = kSendDia;
    // 46, not 45: a 1px border draws ON the box edge, so a 45px box paints
    // 46 rows and the reference's paints 47 (y=884 through y=930).
    //
    // Not a constant any more, because the box GROWS with the draft. At one
    // row it is 46 and every reference measurement above still holds; each
    // further row adds one line height, to a ceiling of six. The row count
    // is last frame's, from the field's own layout cache, for the reason
    // composerRows_ carries.
    const float kInputH = composer_box_h(composerRows_[paneIndex]);

    // The strip's tail, after the context reading: skills loaded, then the
    // plan -- the reference's order. Created here, after the caption, so they
    // follow it in the row.
    if (tbShowSkills && stripPlan.draws(model::StripChip::Skills)) {
        const std::size_t skills = tbSkills;
        {
            const std::string label = skills_chip_label(skills, fit);
            auto skillChip = button(ctx, mk(leftMeta.ent(), 23),
                strip_chip_cfg(label, "skills", tbInk,
                               cname("composer_skills")));
            strip_chip_label(ctx, skillChip.ent(), label, tbInk);
        }
    }
    // New Thread, where the viewer's gate admits: the Sensitive choice
    // (the reference's three-value mode). Off is Standard; "may ask"
    // reserves the transition and a person still approves (0.8.3);
    // "start" is born Sensitive -- the first message already runs under
    // the policy, permanently (the reference's bornSensitiveLabel).
    // The chip cycles off -> may ask -> start -> off.
    if (!capsule && targetKickoff && app.sensitiveGate == AppComponent::Gate::Admitted &&
        stripPlan.draws(model::StripChip::Sensitive)) {
        const bool born = app.newThreadBornSensitive;
        const bool ask = !born && app.newThreadSensitiveAsk;
        const bool on = born || ask;
        auto sens = button(ctx, mk(leftMeta.ent(), 24),
            strip_chip_cfg(tbPlainOrBelow ? ""
                           : born ? "Sensitive: start" : ask ? "Sensitive: may ask"
                                                           : "Sensitive: off",
                           "hand",
                           on ? theme::text_primary() : tbInk,
                           cname("composer_sensitive")));
        strip_chip_label(
            ctx, sens.ent(),
            tbPlainOrBelow ? ""
            : born         ? "Sensitive: start"
            : ask          ? "Sensitive: may ask"
                           : "Sensitive: off",
            on ? theme::text_primary() : tbInk);
        hanabi::a11y::set_name(sens.ent(),
                               born ? "Start in sensitive mode"
                                    : ask ? "The agent may ask to switch this thread to sensitive mode"
                                          : "Standard thread; the agent may not ask for sensitive mode");
        if (sens) {
            if (born) {
                app.newThreadBornSensitive = false;
                app.newThreadSensitiveAsk = false;
            } else if (ask) {
                app.newThreadBornSensitive = true;
                app.newThreadSensitiveAsk = false;
            } else {
                app.newThreadSensitiveAsk = true;
            }
        }
    }
    // The files this conversation changed: a chip beside the skills, and
    // the panel it opens (the reference's 0.8.9).
    if (tbShowChanges && stripPlan.draws(model::StripChip::Changes)) {
        const auto& changed = changes_for(*stripSession, ownPane.transcriptMutation.revision);
        {
            const auto sum = api::changes::summary(changed);
            const std::string label = api::changes::chip_label(
                sum, stripPlan.rung <=
                         static_cast<int>(model::StripRung::ChipGlyphs));
            auto filesChip = button(ctx, mk(leftMeta.ent(), 25),
                strip_chip_cfg(label, "layers", tbInk,
                               cname("composer_changes")));
            strip_chip_label(ctx, filesChip.ent(), label, tbInk);
            if (filesChip) {
                app.changesPopoverOpen = !app.changesPopoverOpen;
                app.composerPopoverPane = paneIndex;
            }
            if (app.escape == EscapeIntent::CloseChangesPanel)
                app.changesPopoverOpen = false;
            if (ownsPopovers)
                render_changes_popover(ctx, parent, app, filesChip.ent(), changed);
        }
    }
    if (tbShowPlan && stripPlan.draws(model::StripChip::Plan)) {
        const std::string planText =
            tbHasPlan ? stripSession->plan->chip_label() : std::string("Goal");
        auto planChip = button(ctx, mk(leftMeta.ent(), 24),
            strip_chip_cfg(tbSqueezed &&
                                   planText.find(" of ") == std::string::npos
                               ? std::string()
                               : planText,
                           "checklist", tbInk,
                           cname("composer_plan")));
        strip_chip_label(
            ctx, planChip.ent(),
            tbSqueezed && planText.find(" of ") == std::string::npos
                ? std::string()
                : planText,
            tbInk);
        if (tbSqueezed) hanabi::a11y::set_name(planChip.ent(), "Plan");
        if (planChip) {
            app.planPopoverOpen = !app.planPopoverOpen;
            app.composerPopoverPane = paneIndex;
        }
        if (app.escape == EscapeIntent::ClosePlanPicker)
            app.planPopoverOpen = false;
        if (ownsPopovers)
            render_plan_popover(ctx, parent, app, planChip.ent(), *stripSession);
    }
    auto row = div(ctx, mk(fieldBand.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kInputH)})
            .with_margin(Margin{.top = pixels(capsule ? 15.0f : 3.0f)})
            .with_padding(Padding{.right = pixels(capsule ? 16.0f : 2.0f),
                                  .left = pixels(capsule ? 16.0f : 2.0f)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(cname("composer_row")));

    const bool stopBeside = toolbarStop;
    const float inputRoom = paneW - (capsule ? 32.0f : 4.0f); (void)stopBeside;
    float inputW = inputRoom < 1.0f ? 1.0f : inputRoom;

    auto inputWrap = div(ctx, mk(row.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(inputW), pixels(kInputH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            // Centred, so the box's spare height splits evenly above
            // and below the words. The 56 floor holds two lines, and
            // a one-line draft used to hug the top of it with thirty
            // points of dead space underneath -- the screenshot that
            // asked for this. As lines arrive the field grows and the
            // padding stays symmetric until the box is measuring the
            // draft itself, at six above and six below.
            .with_justify_content(JustifyContent::FlexStart)
            // An OUTLINE on the strip colour, not a filled pill: the reference app's
            // input interior is the window colour and only the 1px border
            // says where the field is.
            //
            // border_soft, not border. The reference app draws this one outline with
            // `mutedText.opacity(0.25)` and its full-strength `hairline`
            // only on the rule above, and the two are far enough apart to
            // measure: on the reference the rule is (57,57,70) and the
            // field's edge is (45,45,59). hanabi's `border` matches the
            // first and is 17 levels too bright for the second, which put
            // ~710px of wrong-coloured edge on four rows — the largest
            // single term left in this strip once the geometry lined up.
            .with_padding(Padding{.top = pixels(0), .right = pixels(0), .bottom = pixels(0), .left = pixels(0)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(cname("composer_input_wrap")));

    // text_area paints an opaque Theme::Usage::Secondary fill over its
    // rect and drops the caller's with_transparent_bg
    // (afterhours_gaps.md #262); point Secondary/Surface at the strip
    // colour so the field disappears into the outlined box instead of
    // painting a filled panel inside it.
    ctx.theme.secondary = theme::color::to_color(theme::roles().field);
    ctx.theme.surface = theme::color::to_color(theme::roles().field);
    ctx.theme.font = theme::color::to_color(theme::roles().input);
    // Re-asserted, not inherited: ctx.theme is one global struct read at
    // render time, so whatever the sidebar left in font_muted is what this
    // pane's muted text gets (gap #90).
    ctx.theme.font_muted = theme::text_faint();
    // What the empty field says it is for, painted by the pane over the
    // top of the empty field.
    //
    // text_input renders a placeholder itself and this used to be its
    // config; text_area does not render one at all -- "placeholder" does
    // not appear anywhere in text_area.h, while component.h has had it
    // since upstream 5b15bab closed it. So moving the composer to multiline took
    // the hint away with it, and the overlay below is 982376a's code
    // brought back for the widget that still needs it
    // (afterhours_gaps.md #261).
    //
    // The reference app's reads "Message the assistant… (↵)". The key hint is dropped:
    // Roboto has no U+21B5, and a missing codepoint draws nothing at all
    // (gap #48) — a placeholder cannot carry a drawn glyph, because the
    // widget owns the string and its layout. The key that sends is named
    // in words in the meter row's caption instead.
    const bool phSteer = steerMode;
    // A refusing brake overrides both: "Steer the running agent" invites
    // the reader to do the one thing a frozen thread cannot be made to do,
    // and a frozen thread can be running, so that is the string it would
    // otherwise draw.
    const char* placeholder =
        brake.refuses_input  ? "This thread is frozen"
        : targetKickoff       ? capsule ? "What are we working on?" : "Start a new conversation\xe2\x80\xa6"
        : phSteer            ? "Steer the running agent\xe2\x80\xa6"
                             : "Message hanabi\xe2\x80\xa6";
    // The FIELD inside the box is 29px, not the box's 45. Not a style
    // choice: text_input derives its inner padding from the field height
    // (pad_w = h*0.35) and overwrites whatever with_padding the caller
    // passed, so the only way to ask for the reference app's 10px text inset is to
    // pick the height that yields it — 10/0.35 = 28.6. The box still reads
    // as 45px tall because the wrap owns the border and centres the field
    // inside it. See afterhours_gaps.md #65.
    //
    // text_area derives neither -- its padding is a fixed 6/4 and its font
    // size is whatever the caller states -- so 29 survives the move as the
    // ONE-ROW height rather than as the rule that produced it, and the
    // glyphs land on the same pixel either way (measured: byte-identical).
    // Past one row it is the field's grown height, the same number
    // with_auto_grow computes from the same cache.
    const float kFieldH = composer_field_h(composerRows_[paneIndex]);
    // Rounded, because layout rounds the field anyway and the caret
    // probe then reads the fraction as a misalignment.
    const float composerFieldTop =
        std::round(std::max(0.0f, (kInputH - kFieldH) * 0.5f));
    // The PLACEHOLDER's ink, scoped by save/restore. text_input hardcodes
    // `field_label.explicit_text_color = ctx.theme.font_muted` (vendor
    // text_input/component.h:194) and offers no with_placeholder_color, so
    // the hint wears whatever the pane last left in font_muted --
    // `text_faint` (100,100,112). The reference app's is `mutedText` (140,140,166):
    // measured over the two frames' hint rows, the reference's ink peaks at
    // (141,141,165) and hanabi's at (94,94,106), the largest colour gap
    // left in the composer band. text_secondary (142,142,154) is the
    // nearest token and it is two units off the reference app's.
    //
    // Save/restore works here even though gap #90 says a per-widget colour
    // is a frame-wide edit, and the distinction is worth keeping: #90 is
    // about `Theme::Usage::*` values RESOLVED at render time, and this one
    // line COPIES a concrete colour into the entity during the imm build.
    // So the window is the build call, and it is exactly one call wide.
    // (afterhours_gaps.md #105.)
    //
    // Worth 68 of the hint row's 962 differing pixels -- small, and the
    // reason it is small is that the two strings differ ("Message
    // The journal backend... (^)" against "Message hanabi..."), so brighter ink
    // lands on the reference's glyphs for the shared prefix and on bare
    // background after it. It is kept because it is the colour the reference app's
    // source names, not because of the 68px.
    //
    // NOTE this is the same swap that made the SIDEBAR FOOTER worse
    // (REFERENCE.md, "The sidebar footer's three buttons"): there the reference app's
    // 9pt SF Symbols never reach their own colour and hanabi's sprite blits
    // do, so matching the token overshoots. Here both apps' 13px body text
    // reaches full coverage -- the reference's own peak is (141,141,165)
    // against a (140,140,166) token -- so matching the token is right. The
    // rule is not "never match the reference app's token"; it is "measure what lands".
    const auto savedMuted = ctx.theme.font_muted;
    ctx.theme.font_muted = theme::color::to_color(theme::roles().placeholder);
    const bool caretInComposer = ecs::caret_in_composer(ctx.focus_id);
    const bool composerOwnsInput =
        model::composer_holds_keyboard(app.keyboardClaim);
    if (composerYield_.should_yield(static_cast<long long>(ctx.focus_id),
                                    composerIdsLast_[static_cast<size_t>(paneIndex)], caretInComposer,
                                    composerOwnsInput)) {
        ctx.focus_id = ctx.FAKE;
        composerYield_.yield(paneIndex);
    }
    const bool restoreComposerCaret =
        composerYield_.should_restore(paneIndex, composerOwnsInput, caretInComposer);
    if (composerYield_.yielded() && !ecs::any_text_field_focused())
        while (afterhours::input::get_char_pressed() > 0) {
        }
    // The drop above reaches only a caret the composer itself gave up. A
    // surface that owns a field and does not put the caret in it -- the
    // find bar opens with the caret wherever it was, which is usually
    // nowhere -- leaves the queue with no reader at all: nothing drains it,
    // nothing clears it, and the whole run is still sitting there when the
    // composer is next clicked, which is where it lands. So the frame the
    // composer takes the keyboard back is also the frame the queue is spent:
    // what was typed before the claim was addressed to whatever held the
    // keyboard then, and a claim adopts the keyboard, not its backlog.
    //
    // Only on the EDGE. Draining whenever the composer does not hold the
    // keyboard would also eat the run a reader types at a card and then
    // clicks a field to receive (an_overlay_owns_the_typing_too.e2e ends on
    // exactly that), and those characters do reach a field that is entitled
    // to them.
    if (composerOwnsInput && !composerHeldKeyboard_)
        while (afterhours::input::get_char_pressed() > 0) {
        }
    composerHeldKeyboard_ = composerOwnsInput;
    if (restoreComposerCaret) composerYield_.settled();
    // A spacer, not a margin: the widget inherits its config into
    // the field inside it, so a top margin lands twice.
    div(ctx, mk(inputWrap.ent(), 0),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(composerFieldTop)})
            .with_margin(Margin{}).with_padding(Padding{})
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name(cname("composer_field_spacer")));
    // A skill chip needs the session's catalog to know its name, so a
    // draft that mentions one asks for it the way the slash menu does.
    if (!openId.empty() &&
        (replyDraft.find('/') != std::string::npos ||
         replyDraft.find('$') != std::string::npos)) {
        auto& catalog = app.skillCatalogs[openId];
        if (catalog.state == AppComponent::SkillCatalog::State::Unknown)
            catalog.state = AppComponent::SkillCatalog::State::Pending;
    }
    const hanabi::chips::Known chipKnown =
        replyDraft.empty() ? hanabi::chips::Known{}
                           : composer_chips::known_for(app, openId, composerState);
    // The draft and caret the field starts this frame with, so the edit
    // it makes -- typing, a paste, a menu cut -- can be reconciled with
    // the chips below rather than guessed at from the result alone.
    const std::string draftBeforeField = replyDraft;
    std::size_t caretBeforeField = composerState.composerCaret;
    auto composerEp = mk(inputWrap.ent(), 1);
    if (composerEp.first.get().has<afterhours::text_input::HasTextAreaState>()) {
        auto& st = composerEp.first.get().get<afterhours::text_input::HasTextAreaState>();
        caretBeforeField = st.cursor_position;
        edit_actions::apply_pending(static_cast<int>(composerEp.first.get().id), st,
                                    replyDraft, edit_actions::app_clipboard());
        if (st.text() != replyDraft) {
            st.cursor_position =
                composerState.pendingCaret >= 0
                    ? std::min(static_cast<std::size_t>(composerState.pendingCaret),
                               replyDraft.size())
                    : replyDraft.size();
            caretBeforeField = st.cursor_position;
        }
        composerState.pendingCaret = -1;
    }
    const hanabi::return_keys::Modifiers returnMods =
        hanabi::return_keys::current();
    // Command-Shift-Return, read before the widget sees it: the text
    // area turns every Shift+Return into a newline and never calls the
    // submit listener, so this chord has nowhere else to live. The
    // newline it goes on to insert is cleared with the sent draft.
    if (Settings::get().get_send_chords() &&
        composerFocusedLast_[static_cast<std::size_t>(paneIndex)] &&
        hanabi::keys::pressed(hanabi::keys::kEnter) &&
        hanabi::send_chords::classify(returnMods.cmd_or_ctrl(),
                                      returnMods.shift,
                                      returnMods.option) ==
            hanabi::send_chords::Chord::OtherWay) {
        AppComponent::ComposerSubmission submitted;
        submitted.message = snapshot_composer_message(app, replyDraft, composerTarget);
        submitted.withCmd = true;
        submitted.withShift = returnMods.shift;
        submitted.withOption = returnMods.option;
        submitted.chord = hanabi::send_chords::Chord::OtherWay;
        app.composerSubmit = std::move(submitted);
    }
    auto inputRes = afterhours::ui::imm::text_area(
        ctx, composerEp, replyDraft,
        ComponentConfig{}
            .with_line_height(pixels(composer_line_h()))
            .with_max_lines(composer_max_rows())
            // Enter stays ARMED while a create runs, deliberately. The
            // router refuses it and SAYS SO (the reference's own sentence
            // for this state), which is better than a key that silently does
            // nothing -- and it keeps the refusal to one mechanism that a
            // script can actually reach and assert.
            // Read on the frame Return lands, modifiers and all --
            // from the event, not a poll (return_keys.h). The widget
            // breaks the line whenever this is false, which is what
            // Shift and Option both need: it can only poll Shift
            // itself, and it knows nothing about Option.
            .with_submit_on_enter(hanabi::enter_sends(
                Settings::get().get_send_key(), returnMods.cmd,
                returnMods.shift, returnMods.option))
            .with_size(ComponentSize{percent(1.0f), pixels(kFieldH)})
            .with_margin(Margin{})
            .with_transparent_bg()
            .with_custom_text_color(theme::color::to_color(theme::roles().input))
            .with_font_size(composer_font_px())
            .with_alignment(TextAlignment::Left)
            .with_corner_radius(7.0f)
            .with_debug_name(cname("composer_reply_input")));
    // The caret the widget placed sits below its line, by the field's
    // padding counted twice (afterhours_gaps.md #644).
    hanabi::ui::field_caret::align_text_area(inputRes.ent(), ctx.theme);
    // Where byte 0 will draw, for the hint overlay below. It used to
    // state 12px across, which agreed with the field's window-share
    // padding only at the scripted suite's width and put the caret
    // inside the hint's first letter on a wide window, and it centred
    // itself by hand down, which left it a line above the caret.
    const auto composerGlyph =
        hanabi::ui::field_caret::area_glyph_origin(inputRes.ent(),
                                                   ctx.theme);
    ctx.theme.font_muted = savedMuted;
    // The two things text_area does to this field that text_input did
    // not, undone: it paints an opaque Theme::Usage::Secondary fill over
    // the caller's with_transparent_bg (gap #262), and it draws no focused
    // edge at all (gap #263). src/ui/field_chrome.h carries the whole
    // argument, including why neither gap's own proposed workaround is the
    // one used and what the fill actually costs here -- which is not the
    // interior colour the gap describes but 42 pixels of the WRAP's
    // outline, painted over by a field that is percent(1.0f) of it.
    //
    // ctx.theme.accent, because that is the one text_input reads. NOT
    // theme::accent(), which is a different blue, and NOT ctx.theme.focus,
    // which belongs to the :focus-visible ring and is written every frame
    // by focus_visible_system.h -- taking that one would put this field's
    // edge under the ring policy's colour correction and quietly bypass
    // the policy at the same time. Both pinned by `make chrome-gate`.
    // Last frame's row count for next frame's box (composerRows_).
    if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>()) {
        const size_t rows = inputRes.ent()
                                .get<afterhours::text_input::HasTextAreaState>()
                                .layout_cache.line_count();
        composerRows_[paneIndex] = rows < 1 ? 1
                                   : rows > composer_max_rows() ? composer_max_rows()
                                                             : rows;
    }

    const auto composerFieldId = focusable_field(inputRes.ent());
    composerIdsLast_[static_cast<size_t>(paneIndex)] = {static_cast<long long>(composerFieldId),
                                                        static_cast<long long>(inputRes.ent().id)};
    if (app.composerFieldEntities.size() <= static_cast<std::size_t>(paneIndex))
        app.composerFieldEntities.resize(static_cast<std::size_t>(paneIndex) + 1, -1);
    app.composerFieldEntities[static_cast<std::size_t>(paneIndex)] =
        static_cast<long long>(inputRes.ent().id);
    const bool composerFocused =
        inputRes.ent().has<afterhours::text_input::HasTextAreaState>() &&
        inputRes.ent()
            .get<afterhours::text_input::HasTextAreaState>()
            .is_focused;
    hanabi::ui::field_chrome::clear_forced_fill(composerFieldId);
    // Since upstream 409976f (in the 65d5292 pin) text_area also gives its
    // field a 1px control border and, while focused, a 2px accent one
    // (gaps #262/#263 on the library side). The composer's edge is the
    // wrap's hairline, which stays put on focus (`make chrome-gate`), so
    // the field's own border is cleared every frame, both states.
    hanabi::ui::field_chrome::clear_focus_border(composerFieldId);
    if (composerFocused) ctx.theme.focus_ring_thickness = 0.0f;
    // The caret landing in this pane's field IS the pane taking focus:
    // sends, steer and Stop from here go to this pane's thread, and the
    // other pane's composer keeps its own draft untouched.
    // Not on the frame of a press: that frame belongs to the pane's own
    // click-to-focus, and a field still focused from BEFORE the press
    // would otherwise pull the pane straight back.
    // And only on the frame the field GAINS focus: a field that has held
    // focus since before the pane changed hands is history, not a claim.
    const bool gainedFocus =
        composerFocused && !composerFocusedLast_[static_cast<size_t>(paneIndex)];
    composerFocusedLast_[static_cast<size_t>(paneIndex)] = composerFocused;
    // The dock's focus wash, on the frame focus actually changed.
    // The bands are built before the field exists, so they can only
    // read last frame's flag, and a programmatic focus below won't be
    // reported by the widget until next frame either. That lag was
    // invisible while a pane click also reseeded the backdrop and
    // repainted the window; one shared field doesn't move for a
    // click, so the lag became the whole picture.
    const auto paint_focus_wash = [&](bool focused) {
        composerFocusedLast_[static_cast<size_t>(paneIndex)] = focused;
        const theme::Color dock = focused
            ? theme::over_opacity(theme::roles().stripe, theme::roles().dock, 0.02)
            : theme::color::to_color(theme::roles().dock);
        const theme::Color field = focused
            ? theme::over_opacity(theme::roles().stripe, theme::roles().field, 0.02)
            : theme::color::to_color(theme::roles().field);
        if (capsule) return;
        for (auto [entity, colour] : {std::pair{&shelfBand.ent(), dock},
                                      {&toolbarBand.ent(), dock},
                                      {&fieldBand.ent(), field}})
            if (entity->has<afterhours::HasColor>())
                entity->get<afterhours::HasColor>().set(colour);
    };
    if (composerFocused != wasFocused) paint_focus_wash(composerFocused);
    // The caret decides which pane is focused -- normally only when
    // this is NOT already the active composer, since the active one is
    // in the focused pane by definition. The exception is a surface:
    // the focused pane has no composer, so this pane's composer is
    // "active" while `focusedPane` still points at the surface, and
    // everything keyed on focusedPane (a focus request, the typed seed)
    // would aim at a pane that refuses it. A caret here means the
    // reader is HERE.
    if (gainedFocus && (!activeComposer || focusedIsSurface) &&
        !ctx.mouse.just_pressed)
        app.focusedPane = paneIndex;
    // No accent edge on focus: the reference's field keeps its one hairline
    // whether or not it has the caret (liveComposerField's overlay is the
    // same 25% mutedText stroke in both states), and the caret is what
    // says the field is focused. The :focus-visible ring for keyboard
    // travel is a separate indicator and untouched.
    (void)inputWrap;

    // Faint hint text ON TOP of the empty field, via an absolutely
    // positioned on_draw_fg child -- the same pattern the sidebar search
    // uses, and the one this composer used before the widget grew a
    // placeholder of its own. Replaced by real glyphs the moment you type.
    //
    // The box only carries the paint. Where the words go is the
    // field's own glyph origin, in both axes, because centring them
    // in a box of some other height is what moved the baseline with
    // the window and then left it above the caret at every size. The
    // hint is only ever drawn on an EMPTY draft, so one row is the
    // only case.
    const float kComposerHintH = composer_line_h() + 8.0f;
    if (replyDraft.empty()) {
        div(ctx, mk(inputWrap.ent(), 2),
            ComponentConfig{}

                .with_size(
                    ComponentSize{percent(1.0f), pixels(kComposerHintH)})
                .with_absolute_position()
                .with_translate(0.0f, composerFieldTop)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(3)
                .with_on_draw_fg([placeholder, composerGlyph,
                                  px = composer_font_px()](
                                     RectangleType rect) {
                    // The field's size, zoom included, and its glyph
                    // origin: the hint stands in for the text, so the
                    // first keystroke shouldn't move or resize it.
                    afterhours::draw_text(placeholder,
                                          rect.x + composerGlyph.x,
                                          rect.y + composerGlyph.y, px,
                                          theme::color::to_color(theme::roles().placeholder));
                })
                .with_debug_name(cname("composer_placeholder")));
    }

    // A SHADOW HasTextInputState, for the scripted-UI harness only.
    //
    // text_area's state component is HasTextAreaState. It DERIVES from
    // HasTextInputState, but the ECS keys components by exact type id
    // (core/entity.h: componentSet[get_type_id<T>()]), so a query for the
    // base never matches the derived one. The harness knows this and says
    // so in its own source -- expect_selected_text and
    // expect_input_selection both test for either component. The third
    // one, expect_input_text, was left asserting HasTextInputState alone,
    // and it is the only assertion in the harness that reads a field's
    // TEXT. So moving this field to multiline made every composer script
    // fail with "Text input not found: composer_reply_input", and that was
    // the ONLY thing that broke -- not the send key, not the slash menu,
    // not the history walk, not the layout (afterhours_gaps.md #258).
    //
    // vendor/afterhours is read-only here, so the field carries a copy of
    // its text in the component the harness looks for. Nothing reads it
    // but the harness: hanabi's own lookups ask for the area state first
    // (keyboard_focus.h), and is_focused is deliberately left alone on
    // this one so it cannot answer "is a field focused" with a stale yes.
    if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>()) {
        const auto& live =
            inputRes.ent()
                .get<afterhours::text_input::HasTextAreaState>();
        auto& shadow =
            inputRes.ent()
                .addComponentIfMissing<
                    afterhours::text_input::HasTextInputState>();
        if (shadow.text() != live.text()) {
            shadow.storage.clear();
            shadow.storage.insert(0, live.text());
        }
    }

    // Screenshot affordance: HANABI_TEST_FOCUS_COMPOSER=1 force-focuses the
    // composer field so a capture can photograph the caret WITH text in it
    // (verifying caret position). Test-only; ignored when unset.
    //
    // focusable_field, not the wrapper's own id, and that is a SECOND bug
    // on top of the one 8b0bc3d fixed. That commit armed focus-visible so
    // the app's :focus-visible RING would draw; this is the field's own
    // focused BORDER, which is a different indicator and was still
    // missing. focus_id survives a frame only if the widget put itself in
    // `focused_ids` via try_to_grab (systems.h:562), and the only entity
    // in this pair that does is the FIELD child carrying InFocusCluster --
    // so EndUIContextManager dropped the wrapper's id back to ROOT at the
    // end of every frame and text_input's `state.is_focused` was never
    // true. It is the same call session_search_system and
    // rename_modal_system already make.
    if (activeComposer && hanabi::test_hooks::focus_composer())
        ctx.set_focus(focusable_field(inputRes.ent()));

    // A served focus REQUEST, not a flag: every New Thread entry point
    // bumps the counter, so asking twice focuses twice and a second Cmd+N
    // on an open surface puts the caret back in the field. Only the pane
    // the request was made for answers it -- in a split, the other half
    // must not steal the keyboard.
    // A strip popover outranks the request while it is up: the pane
    // click that opened it also offered the caret, and serving that
    // offer now would move focus out of the panel and dismiss it.
    if (app.composer_focus_wanted() && !composer_strip_surface_up(app) &&
        composerTarget.pane_index == app.clamp_pane(app.focusedPane)) {
        app.composerFocusServed = app.composerFocusRequest;
        ctx.set_focus(focusable_field(inputRes.ent()));
        if (inputRes.ent()
                .has<afterhours::text_input::HasTextAreaState>())
            inputRes.ent()
                .get<afterhours::text_input::HasTextAreaState>()
                .was_focused = true;
        paint_focus_wash(true);
    }

    // Opt-in field diagnostics: dump the live text_input state so we can
    // see EXACTLY what the field receives (chars, cursor, h-scroll) —
    // pins down space/backspace/wrap issues instead of guessing across the
    // vendored widget. Gated on HANABI_DBG_INPUT; a no-op when unset.
    if (std::getenv("HANABI_DBG_INPUT") &&
        inputRes.ent().has<afterhours::text_input::HasTextAreaState>()) {
        const auto& st =
            inputRes.ent().get<afterhours::text_input::HasTextAreaState>();
        static std::string s_last;
        std::string cur = st.text();
        if (cur != s_last) {  // only log on change (avoid per-frame spam)
            s_last = cur;
            fprintf(stderr,
                    "[DBG input] focused=%d text_len=%zu cursor=%zu "
                    "inputW=%.1f text=\"%s\"\n",
                    (int)st.is_focused, cur.size(),
                    (size_t)st.cursor_position, inputW, cur.c_str());
        }
    }

    // TWO-STEP ESCAPE, half one: whether the caret was in the field when
    // the key was read. afterhours' text_input blurs on its own read of
    // Escape and offers no way out (afterhours_gaps.md #57), so asking
    // after the rule has run gets the wrong answer. The rule itself is
    // carried out further down, once set_field() exists to do it with.
    const bool escapeFieldFocused =
        inputRes.ent().has<afterhours::text_input::HasTextAreaState>() &&
        inputRes.ent()
            .get<afterhours::text_input::HasTextAreaState>()
            .is_focused;

    // SLASH COMMANDS. A draft that opens with "/" is addressed to this
    // client, not to the agent: the menu below offers the vocabulary, and
    // the router carries out what hanabi can actually do and says plainly
    // what it cannot (src/ui/slash_commands.h has the reasoning per verb).
    //
    // Typing anything at all retires the last command's notice; it is a
    // reply to one keystroke, not a state the strip should keep.
    // The widget takes its input in a later system, so typing shows
    // up as this frame's draft differing from last frame's. A paste
    // says so itself (the chord system saw Command-V), and a restored
    // draft starts as last frame's, so neither arms a command.
    if (replyDraft != composerState.lastSlashDraft) {
        const std::string& before = composerState.lastSlashDraft;
        if (replyDraft.empty() || replyDraft.front() != '/')
            composerState.slashArmed = false;
        else if (before.empty() || before.front() != '/')
            composerState.slashArmed = !app.composerPastePending;
        if (app.slashNoticePane == paneIndex) app.slashNotice.clear();
        app.composerPastePending = false;
    }
    // Putting the caret back in the composer. The focusable element is
    // the text_input's inner FIELD, not the wrapper this call returns:
    // focus set on the wrapper is dropped at end of frame, because only
    // the field registers itself as focusable (afterhours_gaps.md #57).
    // was_focused rides along so the widget does not read the return as a
    // fresh focus and select-all — what follows is the argument, not a
    // replacement for the verb.
    const auto refocus_field = [&]() {
        const auto& kids =
            inputRes.ent().get<afterhours::ui::UIComponent>().children;
        if (kids.empty()) return;
        ctx.set_focus(kids[0]);
        if (inputRes.ent()
                .has<afterhours::text_input::HasTextAreaState>())
            inputRes.ent()
                .get<afterhours::text_input::HasTextAreaState>()
                .was_focused = true;
        paint_focus_wash(true);
    };

    // The find bar just closed and took the caret with it (it owns a field
    // of its own). Put it back where the user was typing.
    //
    // Ungated on purpose, and it is worth writing down why, because the
    // restore above refuses exactly this move. Both ways the bar closes
    // have already taken the caret out of whatever field held it before
    // this runs: Escape blurs the focused field on afterhours' own read of
    // the key (afterhours_gaps.md #57), and a click on the bar's × focuses
    // the × (a click on find_next, which closes nothing, blurs a sidebar
    // search the same way). So there is never a live field here for this to
    // rob, and gating it would only refuse a caret nobody is holding.
    if (app.refocusComposer) {
        app.refocusComposer = false;
        refocus_field();
    }
    if (restoreComposerCaret) {
        ctx.set_focus(focusable_field(inputRes.ent()),
                      afterhours::ui::FocusSource::Grab);
        if (inputRes.ent()
                .has<afterhours::text_input::HasTextAreaState>())
            inputRes.ent()
                .get<afterhours::text_input::HasTextAreaState>()
                .was_focused = true;
        paint_focus_wash(true);
    }

    // INLINE CHIPS. The field just edited a plain string, so first the
    // edit is reconciled with the tokens in it (deleting into a chip
    // takes the chip, typing into one lands after it), then the caret
    // steps out of any interior it may not stand in, and only then are
    // the pills drawn -- over the field's own visual lines, measured
    // with the field's own face, so a chip wraps and scrolls with the
    // sentence instead of being laid out a second time here.
    if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>()) {
        auto& st =
            inputRes.ent().get<afterhours::text_input::HasTextAreaState>();
        const auto reconciled = hanabi::chips::reconcile(
            draftBeforeField, replyDraft, st.cursor_position, chipKnown);
        if (reconciled.changed) {
            replyDraft = reconciled.text;
            st.storage.clear();
            st.storage.insert(0, replyDraft);
            st.cursor_position = std::min(reconciled.caret, replyDraft.size());
            st.clear_selection();
        }
        const std::vector<hanabi::chips::Chip> draftChips =
            hanabi::chips::parse(replyDraft, chipKnown);
        if (!draftChips.empty() && st.is_focused) {
            if (st.has_selection()) {
                // A drag that ends inside a chip holds the whole chip,
                // once, when the pointer lets go. Expanding every frame
                // would also refuse to let a shift-arrow shrink past one.
                if (ctx.mouse.just_released) {
                    const auto [from, to] = hanabi::chips::expand_selection(
                        draftChips, st.selection_start(), st.selection_end());
                    const bool forward = st.cursor_position >= st.selection_start();
                    st.selection_anchor = forward ? from : to;
                    st.cursor_position = forward ? to : from;
                }
            } else if (!reconciled.changed) {
                st.cursor_position = hanabi::chips::snap_caret(
                    draftChips, st.cursor_position, caretBeforeField);
            }
        }
        composerState.composerCaret =
            std::min(st.cursor_position, replyDraft.size());
        const float chipLineH = st.area_config.line_height > 0.0f
                                    ? st.area_config.line_height
                                    : composer_line_h();
        int chipSlot = 0;
        for (std::size_t ci = 0; ci < draftChips.size(); ++ci) {
            const hanabi::chips::Chip& chip = draftChips[ci];
            const std::string name =
                chip.kind == hanabi::chips::Kind::Thread
                    ? composer_chips::thread_name(app, chip)
                    : std::string();
            const std::vector<hanabi::chips::Piece> label =
                hanabi::chips::pieces(replyDraft, chip, name);
            const char* kindWord =
                chip.kind == hanabi::chips::Kind::Quote ? "quote"
                : chip.kind == hanabi::chips::Kind::Thread ? "thread"
                : chip.kind == hanabi::chips::Kind::Skill ? "skill"
                                                          : "file";
            for (std::size_t row = 0; row < st.layout_cache.line_count();
                 ++row) {
                const auto& line = st.layout_cache.line(row);
                const std::size_t from = std::max(chip.begin, line.source_offset);
                const std::size_t to =
                    std::min(chip.end, line.end_offset());
                if (to <= from) continue;
                const float rowY = composerFieldTop + composerGlyph.y +
                                   static_cast<float>(row) * chipLineH -
                                   st.scroll_offset_y;
                // Rows the field has scrolled away don't draw over the
                // shelf above it or the toolbar below.
                if (rowY + chipLineH < composerFieldTop ||
                    rowY > composerFieldTop + kFieldH)
                    continue;
                const std::string rowText =
                    st.layout_cache.line_text(replyDraft, row);
                const auto measure = [&st](std::string_view t) {
                    return st.render_font_name.empty()
                               ? theme::text_px(t, composer_font_px())
                               : afterhours::ui::measure_text_line(
                                     std::string(t), st.render_font_name,
                                     st.render_font_size, 1.0f)
                                     .x;
                };
                const std::size_t lineFrom = from - line.source_offset;
                const std::size_t lineTo =
                    std::min(to - line.source_offset, rowText.size());
                const float x0 = composerGlyph.x +
                                 measure(std::string_view(rowText).substr(0, lineFrom));
                const float x1 = composerGlyph.x +
                                 measure(std::string_view(rowText).substr(0, lineTo));
                const float chipW = std::max(10.0f, x1 - x0 + 8.0f);
                const float chipH = chipLineH + 2.0f;
                std::string words = hanabi::chips::line_text(label, from, to);
                const bool fileIcon =
                    chip.kind == hanabi::chips::Kind::Attachment &&
                    from == chip.begin;
                const float textRoom = chipW - (fileIcon ? 20.0f : 7.0f);
                words = hanabi::text::fit_to_width(
                    words, textRoom, [&](const char* t) {
                        return theme::text_px(t, composer_font_px());
                    });
                const theme::Color ground = theme::over_opacity(
                    theme::accent(), theme::color::to_color(theme::roles().field),
                    chip.kind == hanabi::chips::Kind::Quote ? 0.13 : 0.20);
                const std::string spoken =
                    std::string(kindWord) + " chip: " +
                    (name.empty() ? chip.value : name) +
                    (chip.comment.empty() ? "" : ", " + chip.comment);
                auto pill = button(
                    ctx, mk(inputWrap.ent(), 10 + chipSlot++),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(chipW), pixels(chipH)})
                        .with_absolute_position()
                        .with_translate(x0 - 4.0f, rowY - 4.0f)
                        .with_margin(Margin{})
                        .with_padding(Padding{})
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_skip_tabbing(true)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_render_layer(3)
                        .with_on_draw_fg([words, ground, fileIcon,
                                          px = composer_font_px()](
                                             RectangleType r) {
                            shell::draw_rounded(r, 6.0f, ground);
                            float textX = r.x + 5.0f;
                            if (fileIcon) {
                                hanabi::icons::draw_at(
                                    "paperclip", r.x + 9.0f,
                                    r.y + r.height * 0.5f, 11.0f,
                                    theme::accent());
                                textX = r.x + 17.0f;
                            }
                            afterhours::draw_text(
                                words.c_str(), textX, r.y + 4.0f, px,
                                theme::text_primary());
                        })
                        .with_debug_name(cname(("composer_chip_" +
                                                std::string(kindWord) + "_" +
                                                std::to_string(ci))
                                                   .c_str())));
                hanabi::a11y::set_name(pill.ent(), spoken);
                if (pill) {
                    // A quote's click is its comment door; any other chip
                    // is selected whole, which is what copying or deleting
                    // it wants. There's no source to open from here that
                    // the transcript doesn't open better.
                    refocus_field();
                    if (chip.kind == hanabi::chips::Kind::Quote &&
                        chip.hasCommentSlot) {
                        st.clear_selection();
                        st.cursor_position = chip.commentEnd;
                    } else {
                        st.selection_anchor = chip.begin;
                        st.cursor_position = chip.end;
                    }
                    composerState.composerCaret = st.cursor_position;
                }
            }
        }
    }

    const auto slash_context = [&](const api::OutgoingTarget& target) {
        hanabi::slash::Context c;
        const Pane& owner = app.panes[static_cast<std::size_t>(app.clamp_pane(target.pane_index))];
        const api::Session* s = owner.openSession &&
                                        owner.openSession->summary.id == target.session_id
                                    ? &*owner.openSession : nullptr;
        c.live = s != nullptr;
        c.writable = s != nullptr && !api::access_is_read_only(s->access);
        c.running = !target.session_id.empty() && running_for(app, target);
        c.native = s == nullptr || s->model.harness.empty() || s->model.harness == "native";
        c.claude_code = s != nullptr && s->model.harness == "claude_code";
        c.owner = s != nullptr && (api::access_is_owner(s->access) ||
                                   s->access == api::SessionAccess::Unknown);
        c.sensitive_gate = app.sensitiveGate == AppComponent::Gate::Admitted;
        c.clear_slot_free = app.clearConfirming.count(target.session_id) == 0 &&
                            app.clearArmed.count(target.session_id) == 0;
        if (s != nullptr) {
            c.capabilities_advertised = s->capabilities_advertised;
            c.capabilities = s->capabilities;
        }
        return c;
    };
    const hanabi::slash::Context slashCtx = slash_context(composerTarget);
    const bool slashChoosing = composerState.slashArmed &&
                               hanabi::slash::is_command_text(replyDraft) &&
                               replyDraft.find(' ') == std::string::npos &&
                               replyDraft.find('\n') == std::string::npos;
    const bool draftSections = slashChoosing && replyDraft == "/draft";
    if (slashChoosing && !openId.empty()) {
        auto& catalog = app.skillCatalogs[openId];
        if (catalog.state == AppComponent::SkillCatalog::State::Unknown)
            catalog.state = AppComponent::SkillCatalog::State::Pending;
    }
    std::vector<hanabi::slash_rank::Row> menuRows;
    // One usage read for both menus, so a skill you reach through $ ranks
    // the same way in the slash menu.
    const std::int64_t menuNowUnix =
        static_cast<std::int64_t>(std::time(nullptr));
    const auto usage_of = [&](const std::string& name) {
        const auto it = Settings::get().get_slash_usage().find(name);
        return it == Settings::get().get_slash_usage().end()
                   ? 0.0
                   : hanabi::slash_rank::decayed(it->second.score,
                                                 it->second.updated, menuNowUnix);
    };
    if (slashChoosing) {
        using namespace hanabi::slash_rank;
        std::vector<Row> all;
        int order = 0;
        for (std::size_t i = 0; i < hanabi::slash::all().size(); ++i) {
            const auto& c = hanabi::slash::all()[i];
            const std::string why = hanabi::slash::refusal(c.name, slashCtx);
            all.push_back({Kind::Builtin, std::string(c.name), std::string(c.arg),
                           why.empty() ? std::string(c.blurb) : why,
                           why.empty() ? "Built-in" : "Unavailable", why,
                           static_cast<int>(i), usage_of(std::string(c.name)), order++});
        }
        for (std::size_t i = 0; i < Settings::get().get_templates().size(); ++i) {
            const auto& t = Settings::get().get_templates()[i];
            all.push_back({Kind::Template, t.name, "",
                           hanabi::templates::first_line(t.text), "Template", "",
                           static_cast<int>(i), usage_of(t.name), order++});
        }
        // A ready session catalog replaces the legacy rows whole, so a
        // skill its author hid no longer appears. Pending or failed
        // offers none of them rather than a list nobody vouched for. The
        // catalog is the filter: it carries this session's person-invocable
        // skills and workspace commands, with no disabled or agent-only
        // field for the client to second-guess. Skills spell themselves
        // skill:name here, so one stays reachable beside a built-in or a
        // template of the same name, and the setting can take them out of
        // this menu without touching workspace commands.
        const auto catalogIt = app.skillCatalogs.find(openId);
        const auto catalogState = catalogIt == app.skillCatalogs.end()
                                      ? AppComponent::SkillCatalog::State::Unknown
                                      : catalogIt->second.state;
        if (catalogState == AppComponent::SkillCatalog::State::Ready) {
            for (std::size_t i = 0; i < catalogIt->second.rows.size(); ++i) {
                const auto& e = catalogIt->second.rows[i];
                if (e.kind == "command") {
                    all.push_back({Kind::WorkspaceCommand, e.name, e.argument_hint,
                                   e.description, "Workspace", "",
                                   static_cast<int>(i), usage_of(e.name), order++});
                } else if (Settings::get().get_show_skills_in_slash_menu()) {
                    all.push_back({Kind::Skill, "skill:" + e.name, e.argument_hint,
                                   e.description, "Skill", "",
                                   static_cast<int>(i), usage_of(e.name), order++,
                                   e.name});
                }
            }
        } else if (catalogState == AppComponent::SkillCatalog::State::Absent &&
                   Settings::get().get_show_skills_in_slash_menu() &&
                   ownPane.openSession) {
            // Older servers keep the legacy menu: what this
            // conversation already invoked, most-used first.
            std::vector<std::pair<std::string, int>> invoked;
            for (const auto& m : ownPane.openSession->messages) {
                if (m.kind != api::EventKind::Skill || m.subtitle.empty()) continue;
                const auto it = std::find_if(invoked.begin(), invoked.end(),
                                             [&](const auto& v) { return v.first == m.subtitle; });
                if (it == invoked.end()) invoked.push_back({m.subtitle, 1});
                else ++it->second;
            }
            std::stable_sort(invoked.begin(), invoked.end(),
                             [](const auto& a, const auto& b) { return a.second > b.second; });
            for (const auto& [name, n] : invoked)
                all.push_back({Kind::Skill, "skill:" + name, "",
                               n == 1 ? "Invoked once in this conversation"
                                      : "Invoked " + std::to_string(n) + " times in this conversation",
                               "Skill", "", -1, usage_of(name), order++, name});
        }
        if (draftSections) {
            all.push_back({Kind::SavedDrafts, "draft", "",
                           "Drafts are no longer saved to your account. Unsent text stays on this Mac.",
                           "", "", -1, 0.0, order});
            // Sectioned, in shelf order. The saved-drafts row is not
            // shadowed by the verb it explains.
            menuRows = rank(all, "");
            std::stable_sort(menuRows.begin(), menuRows.end(),
                             [](const Row& a, const Row& b) {
                                 return static_cast<int>(a.kind) < static_cast<int>(b.kind);
                             });
            menuRows.push_back(all.back());
        } else {
            menuRows = rank(all, replyDraft.substr(1));
        }
    }
    // `$` at the caret offers this session's skills wherever in the
    // sentence the caret is, the way `/` at the start offers everything.
    // A pick writes the skill where the `$query` stood and the composer
    // draws it as a chip; on the wire the invocation moves to the front
    // (ui/context_chips.h), because that's the shape the server consumes.
    // Only a ready catalog offers rows, and only its skills -- workspace
    // commands belong to the slash menu, and nobody vouched for the rest.
    // A `$` inside a chip's own words isn't a picker either.
    std::optional<hanabi::chips::SkillSpan> skillSpan =
        slashChoosing ? std::nullopt
                      : hanabi::chips::skill_span_at(
                            replyDraft, composerState.composerCaret);
    if (skillSpan)
        for (const auto& chip : hanabi::chips::parse(replyDraft, chipKnown))
            if (skillSpan->begin >= chip.begin && skillSpan->begin < chip.end) {
                skillSpan.reset();
                break;
            }
    if (skillSpan) {
        using namespace hanabi::slash_rank;
        std::vector<Row> all;
        int order = 0;
        if (const auto it = app.skillCatalogs.find(openId);
            it != app.skillCatalogs.end() &&
            it->second.state == AppComponent::SkillCatalog::State::Ready)
            for (std::size_t i = 0; i < it->second.rows.size(); ++i) {
                const auto& e = it->second.rows[i];
                if (e.kind == "command") continue;
                all.push_back({Kind::Skill, e.name, e.argument_hint,
                               e.description, "Skill", "",
                               static_cast<int>(i), usage_of(e.name), order++});
            }
        menuRows = rank(all, replyDraft.substr(
                                 skillSpan->begin + 1,
                                 skillSpan->end - skillSpan->begin - 1));
    }
    // `@` mentions share the menu (one list over one composer, one set of
    // keys), offered only when the draft is not a slash command.
    // Walked only when the draft (with an open `@`), the catalog or the
    // thread changes -- not every frame a query sits in the box.
    static const std::vector<hanabi::mention::Row> kNoMentions;
    const bool mentionAsked = menuRows.empty() && !skillSpan &&
                              hanabi::mention::span_start(replyDraft).has_value();
    if (mentionAsked &&
        (mentionMemo_.draft != replyDraft ||
         mentionMemo_.revision != app.sessionCatalogRevision ||
         mentionMemo_.exclude != openId || mentionMemo_.webBase != app.webBaseUrl ||
         mentionMemo_.spacesRevision != app.spacesRevision)) {
        mentionMemo_.rows = hanabi::mention::rows(
            app.sessions, replyDraft, app.webBaseUrl, openId,
            [](const auto& s) { return model::is_archived(s); },
            app.spaces,
            [&app](const std::function<void(
                       const api::catalog_packed::Probe&)>& fn) {
                app.coldSessions.scan_packed([&](std::string_view packed) {
                    fn(api::catalog_packed::probe(packed));
                });
            });
        mentionMemo_.spacesRevision = app.spacesRevision;
        mentionMemo_.draft = replyDraft;
        mentionMemo_.revision = app.sessionCatalogRevision;
        mentionMemo_.exclude = openId;
        mentionMemo_.webBase = app.webBaseUrl;
    }
    const std::vector<hanabi::mention::Row>& mentionRows =
        mentionAsked ? mentionMemo_.rows : kNoMentions;
    const int slashCount = static_cast<int>(menuRows.size() +
                                            mentionRows.size());
    bool slashOpen = slashCount > 0 && replyDraft != app.slashDismissedFor;
    if (app.escape == EscapeIntent::CloseSlashMenu && slashOpen) {
        app.slashDismissedFor = replyDraft;
        slashOpen = false;
        // Esc blurs the field too — afterhours' text_input does that
        // itself, on its own read of the key, with no way to opt out
        // (afterhours_gaps.md #57). The keystroke that put the menu away
        // must not also take the caret out of the field.
        refocus_field();
    }
    if (!slashOpen) app.slashMenuIndex = 0;
    if (app.slashMenuIndex >= slashCount) app.slashMenuIndex = 0;
    app.slashMenuOpen = slashOpen;
    // The inline pickers (`@` threads, `$` skills) share this flag: Return
    // belongs to whichever of them is up, not to the send.
    app.mentionMenuOpen =
        slashOpen && (!mentionRows.empty() || skillSpan.has_value());
    app.mentionMenuPane = paneIndex;

    // Writing to the field's own state as well as the draft: the widget
    // keeps its own storage, and a draft change alone leaves the visible
    // text (and the caret) where it was.
    const auto set_field = [&](const std::string& text) {
        replyDraft = text;
        if (!inputRes.ent()
                 .has<afterhours::text_input::HasTextAreaState>())
            return;
        auto& st =
            inputRes.ent().get<afterhours::text_input::HasTextAreaState>();
        st.storage.clear();
        st.storage.insert(0, text);
        st.cursor_position = text.size();
        st.clear_selection();
        // NOT rebuild_line_index(). HasTextAreaState keeps a LineIndex of
        // where every '\n' is, the widget refreshes it at each of its own
        // edits, and an outside write like this one leaves it describing
        // the previous string -- which looks exactly like a bug worth
        // fixing until you check what reads it. In text_area, nothing
        // does: Home and End are move_to_visual_line_*, the vertical moves
        // are visual too, and both read layout_cache, which is rebuilt
        // from the text every frame. The line_index consumers in
        // text_input/utils.h (:334, :355, :403, :410) have no call site in
        // text_area.h at all. See afterhours_gaps.md #307 -- a stale index
        // here is unobservable, and a "fix" for it is a line of code that
        // cannot be tested.
    };

    // The send decided at the top of this frame: empty the field now that
    // there is something that can write to it. The widget keeps its own
    // storage, so clearing replyDraft up there is not enough.
    if (clearFieldAfterSubmit) set_field("");
    if (restoreFieldAfterSubmit) set_field(*restoreFieldAfterSubmit);
    // What this frame's typing or paste brought in. The chip stands
    // from the next frame, when the dock can price it; the value is
    // already out of the field on this one.
    if (quarantine_reply()) set_field(replyDraft);
    // The queue hold follows what this composer has open (a thread switch
    // swaps the composer state, and with it the hold).
    app.queued_editing(app.clamp_pane(paneIndex)) =
        targetKickoff ? 0 : history.editingQueued;

    // Dismissing clears the slot AT ITS SOURCE. Clearing the rendered copy
    // alone would be undone on the very next frame, which is the shape of
    // bug that makes a dismiss control feel broken rather than absent.
    if (app.requestComposerNoticeDismiss) {
        app.requestComposerNoticeDismiss = false;
        switch (notices.dismiss()) {
            case model::NoticeSlot::Send:
                app.composerRestore.clear();
                break;
            case model::NoticeSlot::Outbox:
                composerState.outboxNoticeDismissed = true;
                break;
            case model::NoticeSlot::Command:
                app.slashNotice.clear();
                break;
            case model::NoticeSlot::Attachment:
                composerState.attachmentNotice.clear();
                break;
            case model::NoticeSlot::None:
                break;
        }
    }

    // The ghost is paint only. Tab is the one key that turns a concrete
    // example into selected field text; Enter still completes or runs
    // the verb alone.
    {
        const std::string ghost = composerState.slashArmed
                                      ? hanabi::slash::ghost(replyDraft, slashCtx)
                                      : "";
        if (!ghost.empty()) {
            const std::string shown =
                (replyDraft.empty() || replyDraft.back() == ' ' ? "" : " ") + ghost;
            const std::string draftAt = replyDraft;
            div(ctx, mk(inputWrap.ent(), 3),
                ComponentConfig{}

                    .with_size(ComponentSize{percent(1.0f), pixels(composer_line_h() + 8.0f)})
                    .with_absolute_position()
                    .with_translate(0.0f, composerFieldTop)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(3)
                    .with_on_draw_fg([shown, draftAt, composerGlyph,
                                      px = composer_font_px()](
                                         RectangleType rect) {
                        // The field's origin and size, like the hint:
                        // the ghost continues the draft's own glyphs,
                        // so it stands on their line rather than above it.
                        afterhours::draw_text(
                            shown.c_str(),
                            rect.x + composerGlyph.x +
                                theme::text_px(draftAt, px),
                            rect.y + composerGlyph.y, px,
                            theme::text_faint());
                    })
                    .with_debug_name(cname("composer_slash_ghost")));
        }
        const hanabi::slash::Command* tabCmd = nullptr;
        if (composerState.slashArmed && hanabi::slash::is_command_text(replyDraft)) {
            const auto parsed = hanabi::slash::parse(replyDraft);
            if (parsed.args.empty()) tabCmd = hanabi::slash::find(parsed.verb);
            if (tabCmd == nullptr && slashOpen && app.slashMenuIndex >= 0 &&
                app.slashMenuIndex < static_cast<int>(menuRows.size()) &&
                menuRows[static_cast<std::size_t>(app.slashMenuIndex)].kind ==
                    hanabi::slash_rank::Kind::Builtin)
                tabCmd = &hanabi::slash::all()[static_cast<std::size_t>(
                    menuRows[static_cast<std::size_t>(app.slashMenuIndex)].index)];
        }
        if (tabCmd != nullptr && !tabCmd->example.empty() &&
            hanabi::slash::refusal(tabCmd->name, slashCtx).empty() && composerFocused &&
            hanabi::keys::pressed(hanabi::keys::kTab) && !hanabi::keys::shift_down()) {
            const std::string prefix = "/" + std::string(tabCmd->name) + " ";
            const std::string text = prefix + std::string(tabCmd->example);
            set_field(text);
            composerState.slashArmed = true;
            composerState.tabExample = text;
            if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>()) {
                auto& st = inputRes.ent().get<afterhours::text_input::HasTextAreaState>();
                st.selection_anchor = prefix.size();
                st.cursor_position = text.size();
            }
            refocus_field();
            app.refocusComposer = true;  // after Tab traversal has its say
        }
        if (!composerState.tabExample.empty() && replyDraft != composerState.tabExample)
            composerState.tabExample.clear();
    }

    // A refused create put the text and the ordered files back in this
    // composer's slot; this is where the field itself catches up. Once,
    // and only in the composer the message was typed in.
    if (restoreHere && !app.composerRestore.adopted) {
        app.composerRestore.adopted = true;
        set_field(replyDraft);
    }

    // TWO-STEP ESCAPE, half two.
    //
    // One press used to empty the box outright: a reader who reached for
    // Escape to dismiss something, with a stale caret in the field, lost
    // what they had typed with no warning and no undo. The rule is now a
    // total function (ecs/composer_escape.h) and this is the only place
    // that carries it out -- there is one composer, so there is one Escape.
    // Only this composer's own arm is this composer's to retire. In a
    // split the other pane renders every frame too, and its different
    // slot was disarming a live arm before the second press could
    // land, so Escape never cleared a draft beside another pane.
    if (app.composerEscape.armed_slot == composerStateKey)
        model::retire_stale_arm(app.composerEscape, composerStateKey,
                                escapeIn.identity(), escapeIn.now_ms);
    if (app.escape == EscapeIntent::ClearTranscript && escapeFieldFocused &&
        history.editingQueued != 0 && app.held_edit(openId) != nullptr) {
        // Escape re-queues the original, exactly as it was taken off.
        const std::string original = app.held_edit(openId)->original;
        const std::string stashed = history.stashedDraft;
        history.editingQueued = 0;
        close_queued_edit(app, composerTarget, original, true);
        set_field(stashed);
        refocus_field();
        app.escape = EscapeIntent::None;
    }
    if (app.escape == EscapeIntent::ClearTranscript && escapeFieldFocused) {
        // A notice on screen is transient UI: Escape spends itself
        // dismissing it, exactly as it does on a menu, and the draft is
        // not armed by the same press. Step one is always "put away the
        // thing that is up".
        escapeIn.transient_up =
            app.escapeDismissedTransient || notices.any();
        escapeIn.field_focused = true;
        escapeIn.surface_can_close =
            targetKickoff && !ownPane.newThreadReturnId.empty();
        switch (model::resolve_composer_escape(app.composerEscape,
                                               escapeIn)) {
            case model::ComposerEscapeStep::Cleared:
                // The TEXT only. Staged files are not the box's contents
                // and have their own per-file remove; a keystroke that
                // silently unlinked them would be the defect this whole
                // rule exists to refuse.
                set_field("");
                refocus_field();
                break;
            case model::ComposerEscapeStep::Armed:
            case model::ComposerEscapeStep::KeptStaged:
                // The keystroke that put the sentence up must not also
                // take the caret out of the field, or the second press
                // lands somewhere else and the reader is told a lie.
                refocus_field();
                break;
            case model::ComposerEscapeStep::ClosedSurface:
                app.requestCloseNewThread = true;
                break;
            case model::ComposerEscapeStep::DismissedTransient:
                if (notices.any()) app.requestComposerNoticeDismiss = true;
                break;
            case model::ComposerEscapeStep::ReleasedFocus:
            case model::ComposerEscapeStep::Ignored:
                break;
        }
    }
    // A refused /issue comes back to the composer it was typed in.
    if (!app.issueRestoreSessionId.empty() && app.issueRestoreSessionId == openId) {
        set_field(app.issueRestoreDraft);
        app.issueRestoreDraft.clear();
        app.issueRestoreSessionId.clear();
        app.issueError.clear();
    }
    if (app.forkRestoreSessionId == openId && !app.forkError.empty()) {
        set_field(app.forkRestoreDraft);
        app.slashNotice = app.forkError;
        app.slashNoticePane = paneIndex;
        app.forkRestoreDraft.clear();
        app.forkRestoreSessionId.clear();
        app.forkError.clear();
    }

    const auto set_target_field = [&](const api::OutgoingTarget& target,
                                      const std::string& text) {
        auto& targetState = staged_state(target);
        targetState.replyDraft = text;
        targetState.persistedReplyDraft = text;
        api::disk_cache::save_draft_state_async(
            model::persisted_reply_key(target.pane_index,
                                       target.draft_key),
            api::disk_cache::Draft{text, targetState.attachments});
        if (target == composerTarget) set_field(text);
    };
    if (app.serverDrafts.picked && app.serverDrafts.pane == paneIndex) {
        set_target_field(composerTarget, *app.serverDrafts.picked);
        app.serverDrafts.picked.reset();
    }

    const auto note_use = [&](const std::string& name) {
        const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
        const auto it = Settings::get().get_slash_usage().find(name);
        Settings::get().note_slash_use(
            name, now,
            it == Settings::get().get_slash_usage().end()
                ? 0.0
                : hanabi::slash_rank::decayed(it->second.score, it->second.updated, now));
    };
    const auto run_slash = [&](hanabi::slash::Parsed p,
                               const std::string& typed,
                               const api::OutgoingTarget& target,
                               const api::OutgoingMessage* captured) {
        if (!staged_state(target).tabExample.empty() &&
            typed == staged_state(target).tabExample) {
            staged_state(target).tabExample.clear();
            p.args.clear();
        }
        const auto notice = [&](const std::string& words, bool keep = true) {
            app.slashNotice = words;
            app.slashNoticePane = target.pane_index;
            set_target_field(target, keep ? typed : "");
        };
        const auto words_message = [&](const std::string& text) {
            api::OutgoingMessage message =
                captured != nullptr ? *captured
                                    : snapshot_composer_message(app, text, target);
            message.text = text;
            return message;
        };
        // /skill:name is this client's spelling, not the server's. It
        // resolves against the catalog the session actually served --
        // a name nobody vouched for, or a catalog that hasn't arrived,
        // keeps the draft and says why, because sending the spelling
        // itself would ask the server to invoke words it never offered.
        if (p.verb.rfind("skill:", 0) == 0) {
            const std::string wanted = p.verb.substr(6);
            if (target.session_id.empty()) {
                notice("Open a session first.");
                return;
            }
            auto& catalog = app.skillCatalogs[target.session_id];
            if (catalog.state != AppComponent::SkillCatalog::State::Ready) {
                if (catalog.state == AppComponent::SkillCatalog::State::Unknown)
                    catalog.state = AppComponent::SkillCatalog::State::Pending;
                notice("This thread's skill list hasn't arrived yet, so "
                       "/skill:" + wanted + " can't be resolved.");
                return;
            }
            const api::SkillCatalogEntry* found = nullptr;
            for (const auto& e : catalog.rows)
                if (e.kind != "command" &&
                    hanabi::slash::lowered(e.name) == wanted)
                    found = &e;
            if (found == nullptr) {
                notice("No skill named " + wanted + " in this thread's list.");
                return;
            }
            note_use(found->name);
            api::OutgoingMessage message = words_message(
                "/" + found->name + (p.args.empty() ? "" : " " + p.args));
            remember_composer_snapshot(message);
            consume_composer_snapshot(message);
            dispatch_message(app, std::move(message));
            app.slashNotice.clear();
            set_target_field(target, "");
            return;
        }
        const hanabi::slash::Command* cmd = hanabi::slash::find(p.verb);
        if (cmd == nullptr && p.args.empty()) {
            if (const auto* tpl = hanabi::templates::find(
                    p.verb, Settings::get().get_templates())) {
                note_use(tpl->name);
                app.slashNotice.clear();
                set_target_field(target, tpl->text);
                return;
            }
        }
        if (cmd == nullptr) {
            // Unknown words are how skills and workspace commands run.
            // On New Chat a bare token has no session to invoke in, so
            // it gets the sentence instead of a conversation nobody
            // meant to start.
            if (target.session_id.empty() && p.args.empty()) {
                notice("No command or skill named /" + p.verb +
                       " here. Pick from the / menu, or add your message after it.");
                return;
            }
            note_use(p.verb);
            api::OutgoingMessage message = words_message(typed);
            remember_composer_snapshot(message);
            consume_composer_snapshot(message);
            if (target.session_id.empty()) app.request_kickoff(std::move(message));
            else dispatch_message(app, std::move(message));
            app.slashNotice.clear();
            set_target_field(target, "");
            return;
        }
        const hanabi::slash::Context ctx2 = slash_context(target);
        if (const std::string why = hanabi::slash::refusal(cmd->name, ctx2);
            !why.empty()) {
            notice(why);
            return;
        }
        note_use(std::string(cmd->name));
        const std::string name(cmd->name);
        // The verbs that describe a backend this chat doesn't have.
        // Sending one anyway would either fail three systems later or
        // carry a local chat's id into a service that shouldn't hear
        // about it, so the answer stands here, in words.
        if (api::chat_provider::is_id(target.session_id) &&
            (name == "compact" || name == "clear" || name == "mode" ||
             name == "fast" || name == "sensitive-experimental" ||
             name == "issue" || name == "effort" || name == "autocompact")) {
            notice("That command belongs to the backend, and this chat "
                   "lives on this Mac.");
            return;
        }

        if (name == "new") {
            if (p.args.empty() && (captured == nullptr || captured->attachments.empty())) {
                app.requestNewThread = true;
                app.slashNotice.clear();
                set_target_field(target, "");
                return;
            }
            if (app.kickoffPending) { notice("Still starting this conversation."); return; }
            api::OutgoingMessage message = words_message(p.args);
            message.target = {target.pane_index, "", "__kickoff__"};
            remember_composer_snapshot(message);
            consume_composer_snapshot(captured != nullptr ? *captured : message);
            app.request_kickoff(std::move(message));
            app.slashNotice.clear();
            set_target_field(target, "");
            return;
        }
        if (name == "compact") {
            api::CompactionRequest req;
            if (const auto* g = app.compaction_gesture(target.session_id);
                g != nullptr && !g->last.idempotency_key.empty())
                req = g->last;
            else
                req.idempotency_key = api::attachments::make_local_id();
            req.apply = Settings::get().get_apply_mode();
            req.instructions = p.args;
            app.requestCompaction =
                AppComponent::CompactionAsk{target.session_id, target.pane_index, req};
            notice("Compacting\xe2\x80\xa6", false);
            return;
        }
        if (name == "clear") {
            app.clearConfirming.insert(target.session_id);
            app.slashNotice.clear();
            set_target_field(target, p.args);
            return;
        }
        if (name == "rename" || name == "title") {
            const std::size_t nl = p.args.find('\n');
            const std::string title = p.args.substr(0, nl);
            const std::string rest =
                name == "title" && nl != std::string::npos ? p.args.substr(nl + 1) : "";
            if (title.empty()) {
                notice(name == "rename" ? "Type the new name after /rename."
                                        : "Type the new name after /title.");
                return;
            }
            if (target.session_id.empty()) {
                // New Chat: the name rides the create, and the lines
                // after it are the first message.
                app.slashTitle = title;
                if (rest.empty()) {
                    app.newThreadName = title;
                    notice("This chat will be called " + title + ".", false);
                    return;
                }
                api::OutgoingMessage message = words_message(rest);
                remember_composer_snapshot(message);
                consume_composer_snapshot(message);
                app.newThreadName = app.slashTitle;
                app.slashTitle.clear();
                app.request_kickoff(std::move(message));
                app.slashNotice.clear();
                set_target_field(target, "");
                return;
            }
            if (app.renamePending || !app.requestRenameId.empty()) {
                notice("A rename is already in flight.");
                return;
            }
            app.requestRenameId = target.session_id;
            app.requestRenameTitle = title;
            app.requestRenamePane = target.pane_index;
            app.renamePending = true;
            if (!rest.empty()) {
                api::OutgoingMessage message = words_message(rest);
                remember_composer_snapshot(message);
                consume_composer_snapshot(message);
                dispatch_message(app, std::move(message));
            }
            notice("Renaming\xe2\x80\xa6", false);
            return;
        }
        if (name == "draft") {
            notice("Drafts are no longer saved to your account. Unsent text stays on this Mac.",
                   false);
            return;
        }
        if (name == "feedback") {
            open_bug_report(app, "composer");
            if (!p.args.empty()) app.bugReportText = p.args;
            app.slashNotice.clear();
            set_target_field(target, "");
            return;
        }
        if (name == "mode" || name == "fast") {
            if (name == "fast") {
                if (captured != nullptr && !captured->attachments.empty()) {
                    notice("/fast cannot carry attachments or pasted content. Send or remove them first.");
                    return;
                }
                if (p.args != "on" && p.args != "off") {
                    notice("Usage: /fast <on | off>");
                    return;
                }
            } else if (p.args != "plan" && p.args != "manual") {
                notice("Usage: /mode <plan | manual>");
                return;
            }
            api::OutgoingMessage message = words_message(typed);
            consume_composer_snapshot(message);
            dispatch_message(app, std::move(message));
            app.slashNotice.clear();
            set_target_field(target, "");
            return;
        }
        if (name == "sensitive-experimental") {
            if (!target.session_id.empty()) {
                AppComponent::QueueJob job;
                job.kind = AppComponent::QueueJob::Kind::SwitchSensitive;
                job.sessionId = target.session_id;
                job.pane = target.pane_index;
                app.queueJobs.push_back(std::move(job));
                notice("Switching this session to sensitive mode\xe2\x80\xa6", false);
                return;
            }
            if (app.kickoffPending) { notice("Still starting this conversation."); return; }
            if (p.args.empty()) {
                app.newThreadBornSensitive = true;
                notice("This thread will start in sensitive mode.", false);
                return;
            }
            api::OutgoingMessage message = words_message(p.args);
            remember_composer_snapshot(message);
            consume_composer_snapshot(message);
            app.newThreadBornSensitive = true;
            app.newThreadSensitiveAsk = false;
            app.request_kickoff(std::move(message));
            app.slashNotice.clear();
            set_target_field(target, "");
            return;
        }
        if (name == "issue") {
            if (p.args.empty()) { notice("Type what needs doing after /issue."); return; }
            if (app.issuePending || !app.requestIssueText.empty()) {
                notice("An issue is already being filed.");
                return;
            }
            app.requestIssueText = p.args;
            app.requestIssueSession = target.session_id;
            app.requestIssuePane = target.pane_index;
            notice("Filing the issue\xe2\x80\xa6", false);
            return;
        }
        if (name == "fork" || name == "btw") {
            if (name == "btw" && p.args.empty()) {
                notice("Type a question after /btw.");
                return;
            }
            if (name == "fork" && p.args.empty() && ctx2.running) {
                notice("Wait for the current run to finish.");
                return;
            }
            if (!app.client_for(target.session_id) ||
                !app.client_for(target.session_id)->supports_fork()) {
                notice("This connection does not offer this command.");
                return;
            }
            if (app.forkPending || !app.requestForkSourceId.empty()) {
                notice("A fork is already being created.");
                return;
            }
            app.requestForkSourceId = target.session_id;
            app.requestForkPane = target.pane_index;
            if (p.args.empty()) {
                app.requestForkMessage.reset();
                app.requestForkTitle.clear();
                notice("Forking\xe2\x80\xa6", false);
            } else {
                api::OutgoingMessage message = words_message(p.args);
                remember_composer_snapshot(message);
                consume_composer_snapshot(message);
                app.requestForkMessage = std::move(message);
                app.requestForkTitle = name == "btw" ? hanabi::slash::btw_title(p.args) : "";
                app.forkRestoreDraft = typed;
                app.forkRestoreSessionId = target.session_id;
                notice(name == "btw" ? "Creating BTW fork\xe2\x80\xa6" : "Forking\xe2\x80\xa6",
                       false);
            }
            return;
        }
        if (name == "queue") {
            if (p.args.empty()) { notice("Type the message to queue after /queue."); return; }
            if (hanabi::slash::is_command_text(p.args)) {
                notice("/queue can't queue another command. Send the command itself.");
                return;
            }
            api::OutgoingMessage message = words_message(p.args);
            message.apply = api::Apply::EndOfTurn;
            remember_composer_snapshot(message);
            consume_composer_snapshot(message);
            const bool busy = running_for(app, target);
            dispatch_message(app, std::move(message));
            notice(busy ? "Queued for the end of the turn" : "Sent", false);
            return;
        }
        if (name == "model" || name == "effort" || name == "autocompact") {
            if (app.requestSessionOptions || app.tuningFuture.valid()) {
                notice("Waiting for the server to confirm the last change.");
                return;
            }
            api::SessionOptionsPatch patch;
            std::string said;
            if (name == "model") {
                if (p.args.empty() || p.args == "default") {
                    patch = api::SessionOptionsPatch::unset_model();
                    said = "Model: back to the default\xe2\x80\xa6";
                } else {
                    std::string id = p.args;
                    for (const auto& h : app.modelMenu.menu.harnesses)
                        for (const auto& m : h.models)
                            if (m.key == p.args || m.name == p.args ||
                                hanabi::models::display_name(m.key) == p.args)
                                id = m.key;
                    patch = api::SessionOptionsPatch::set_model(id);
                    said = "Model: " + id + "\xe2\x80\xa6";
                }
            } else if (name == "effort") {
                if (p.args.empty() || p.args == "default") {
                    patch = api::SessionOptionsPatch::unset_effort();
                    said = "Effort: back to the default\xe2\x80\xa6";
                } else if (p.args == "low" || p.args == "medium" || p.args == "high" ||
                           p.args == "xhigh" || p.args == "max") {
                    patch = api::SessionOptionsPatch::set_effort(p.args);
                    said = "Effort: " + p.args + "\xe2\x80\xa6";
                } else {
                    notice("Usage: /effort <low|medium|high|xhigh|max | default>");
                    return;
                }
            } else {
                const auto a = p.args.empty()
                                   ? hanabi::slash_extras::AutocompactArg{true, 0, ""}
                                   : hanabi::slash_extras::parse_autocompact(p.args);
                if (!a.ok || (!p.args.empty() && p.args != "default" && a.pct == 0)) {
                    notice("Say a percentage from 25 to 90, or default.");
                    return;
                }
                patch = a.pct == 0 ? api::SessionOptionsPatch::unset_autocompact()
                                   : api::SessionOptionsPatch::set_autocompact(a.pct);
                said = a.pct == 0 ? "Compaction boundary: back to the default\xe2\x80\xa6"
                                  : "Compaction boundary: " + std::to_string(a.pct) + "%\xe2\x80\xa6";
            }
            app.requestSessionOptions = AppComponent::SessionOptionsAsk{
                target.session_id, target.pane_index, patch};
            notice(said, false);
            return;
        }
        // /goal and /plan normally bypass this entirely; the menu can
        // still run a bare one, and it goes as ordinary input.
        api::OutgoingMessage message = words_message(typed);
        remember_composer_snapshot(message);
        consume_composer_snapshot(message);
        if (target.session_id.empty()) app.request_kickoff(std::move(message));
        else dispatch_message(app, std::move(message));
        app.slashNotice.clear();
        set_target_field(target, "");
    };

    // Choosing a row: a verb that wants an argument completes into the
    // field so it can be typed; one that does not runs immediately.
    const auto choose_slash = [&](int index) {
        if (index < 0 || index >= slashCount) return;
        const int beforeMentions =
            static_cast<int>(menuRows.size());
        if (index >= beforeMentions) {
            // A thread: its web URL replaces the `@query`, and the menu
            // is done -- a finished mention wants nothing typed after it.
            const auto& row =
                mentionRows[static_cast<std::size_t>(index - beforeMentions)];
            // A chip token in the draft, the canonical URL on the wire
            // (ui/context_chips.h): the reader sees the thread's name,
            // and the title still never leaves this Mac.
            set_field(hanabi::mention::completed(
                replyDraft, row.space ? hanabi::mention::space_reference(row.id)
                                      : composer_chips::thread_token_for(row.id, row.title)));
            app.slashDismissedFor = replyDraft;
            app.slashMenuOpen = false;
            app.mentionMenuOpen = false;
            slashOpen = false;
            refocus_field();
            return;
        }
        const auto& row = menuRows[static_cast<std::size_t>(index)];
        using Kind = hanabi::slash_rank::Kind;
        if (row.kind == Kind::SavedDrafts) {
            app.slashNotice =
                "Drafts are no longer saved to your account. Unsent text stays on this Mac.";
            app.slashNoticePane = paneIndex;
        } else if (!row.unavailable.empty()) {
            app.slashNotice = row.unavailable;
            app.slashNoticePane = paneIndex;
        } else if (row.kind == Kind::Template) {
            set_field(Settings::get().get_templates()[static_cast<std::size_t>(row.index)].text);
            composerState.slashArmed = false;
            app.slashNotice.clear();
        } else if (row.kind == Kind::Builtin) {
            const auto& cmd = hanabi::slash::all()[static_cast<std::size_t>(row.index)];
            if (cmd.arg.empty()) {
                hanabi::slash::Parsed p;
                p.matched = true;
                p.verb = std::string(cmd.name);
                p.known = true;
                run_slash(p, hanabi::slash::completion(cmd), composerTarget, nullptr);
            } else {
                set_field(hanabi::slash::completion(cmd));
                composerState.slashArmed = true;
            }
        } else if (skillSpan) {
            // A `$` pick, mid-sentence: the skill takes the query's place,
            // the words after it stay, and the caret lands where typing
            // carries on rather than at the end of the draft.
            const auto done =
                hanabi::chips::skill_completed(replyDraft, *skillSpan, row.name);
            set_field(done.text);
            if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>())
                inputRes.ent()
                    .get<afterhours::text_input::HasTextAreaState>()
                    .cursor_position = done.caret;
            composerState.composerCaret = done.caret;
            note_use(row.name);
            composerState.slashArmed = false;
            app.slashNotice.clear();
        } else {
            // A skill or workspace command completes into the field as the
            // slash words themselves, not the skill:name spelling the
            // menu showed. Return then sends them, which is how the
            // server invokes it.
            set_field("/" + (row.value.empty() ? row.name : row.value) + " ");
            composerState.slashArmed = true;
            app.slashNotice.clear();
        }
        app.slashDismissedFor = replyDraft;
        app.slashMenuOpen = false;
        slashOpen = false;
        // A click landed focus on the row; typing the argument needs
        // the field back.
        refocus_field();
    };

    // Enter with the menu up takes the highlighted row; with it down (the
    // draft has reached its argument) it runs what was typed.
    if (slashSubmit) {
        AppComponent::ComposerSubmission submitted =
            std::move(*slashSubmit);
        if (submitted.message.target == composerTarget && slashOpen) {
            choose_slash(app.slashMenuIndex);
        } else if (!hanabi::slash::is_command_text(submitted.message.text)) {
            // An Enter meant for a mention picker that closed under it:
            // the words go back in the box, untouched and unsent.
            set_field(submitted.message.text);
        } else {
            run_slash(hanabi::slash::parse(submitted.message.text),
                      submitted.message.text, submitted.message.target,
                      &submitted.message);
        }
    }

    // Up/Down belong to the menu while it is up — the history walk below
    // stands down so one keystroke never does two things.
    if (slashOpen && slashCount > 0 &&
        inputRes.ent().has<afterhours::text_input::HasTextAreaState>() &&
        inputRes.ent()
            .get<afterhours::text_input::HasTextAreaState>()
            .is_focused) {
        const int count = slashCount;
        if (hanabi::keys::pressed(hanabi::keys::kUp))
            app.slashMenuIndex = (app.slashMenuIndex + count - 1) % count;
        if (hanabi::keys::pressed(hanabi::keys::kDown))
            app.slashMenuIndex = (app.slashMenuIndex + 1) % count;
    }

    // HISTORY WALK. Up recalls the previous sent message, Down steps back
    // toward the draft you were writing. Only while THIS field has focus:
    // unfocused, the same arrows scroll the transcript (which is why that
    // block upstream skips itself when a text field is focused).
    //
    // The arrows are not bound to any InputAction (preload.cpp), and the
    // text_input widget itself does nothing with them, so nothing upstream
    // has already eaten the keystroke.
    if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>()) {
        auto& st =
            inputRes.ent().get<afterhours::text_input::HasTextAreaState>();
        const std::string typed = st.text();
        const size_t caret = std::min(st.cursor_position, typed.size());
        // A draft with line breaks in it wants Up/Down for the caret, so
        // the walk only claims the keystroke at the edges of the text.
        // The arrows have one owner (ecs/arrow_system.h); the slash menu
        // is the exception it does not know about yet, and it drives its
        // own selection off the same keys — so the walk stands aside
        // while that menu is up.
        const bool mine = st.is_focused && !slashOpen &&
                          app.arrow == ArrowIntent::TextField;
        const bool walkBack = mine && app.arrowDelta < 0 &&
                              caret_on_first_line(typed, caret);
        const bool walkForward = mine && app.arrowDelta > 0 &&
                                 caret_on_last_line(typed, caret);
        const auto recall = [&](const std::string& text) {
            st.storage.clear();
            st.storage.insert(0, text);
            st.cursor_position = text.size();
            st.clear_selection();
            replyDraft = text;
        };
        // QUEUED FIRST: Up from the draft opens the newest message
        // the server holds, taking it off the queue while it's edited.
        // Down puts it back and returns to the draft. One held edit at
        // a time is the honest bound here -- walking to an older row
        // would mean holding several people's messages off the server
        // at once, and the reference's per-offset buffers are the
        // recall lane's work, not a thing to fake.
        const auto rowsHere = targetKickoff
            ? std::vector<hanabi::composer_queue::Row>{}
            : app.queue_rows(openId, ownPane.openSession ? &*ownPane.openSession : nullptr);
        const hanabi::composer_queue::Row* newest = nullptr;
        for (const auto& row : rowsHere)
            if (row.kind == hanabi::composer_queue::Kind::Server && row.full_text)
                newest = &row;
        if (history.editingQueued != 0 && app.held_edit(openId) == nullptr)
            history.editingQueued = 0;
        bool walked = false;
        if (walkBack && history.walkIndex == 0 && history.editingQueued == 0 &&
            newest != nullptr) {
            if (!history.attachments.empty()) {
                app.composerRestore.target = composerTarget;
                app.composerRestore.notice =
                    "Stash the draft's attachments before editing a queued message.";
                app.composerRestore.offerRetry = false;
                app.composerRestore.adopted = false;
            } else if (open_queued_edit(app, paneIndex, *newest, typed)) {
                recall(newest->text);
            }
            walked = true;
        } else if (walkBack && history.editingQueued != 0) {
            walked = true;  // the held edit is as far back as this goes
        } else if (walkForward && history.editingQueued != 0 &&
                   !composerState.heldSecrets.empty()) {
            walked = true;  // the chip holds this edit here too
        } else if (walkForward && history.editingQueued != 0) {
            const std::string stashed = history.stashedDraft;
            history.editingQueued = 0;
            close_queued_edit(app, composerTarget, typed, true);
            recall(stashed);
            walked = true;
        }
        const bool atOldest = history.walkIndex >= history.sent.size();
        const bool atDraft = history.walkIndex == 0;
        if (walked) {
            // handled above
        } else if (walkBack && !atOldest) {
            if (atDraft) history.stashedDraft = typed;
            history.walkIndex++;
            recall(history.sent[history.sent.size() - history.walkIndex]);
        } else if (walkForward && !atDraft) {
            history.walkIndex--;
            recall(history.walkIndex == 0
                       ? history.stashedDraft
                       : history.sent[history.sent.size() -
                                      history.walkIndex]);
        }
    }

    // ENTER-TO-SEND. afterhours' text_input fires on_submit on Enter
    // (WidgetPress == ENTER, preload.cpp) IF the entity carries a
    // HasTextInputListener — the imm wrapper doesn't attach one, so a naked
    // text_input swallowed Enter and the ONLY way to send was clicking the
    // button (the owner: "HOW DO I SEND A MESSAGE"). Attach a listener whose
    // on_submit sets the SAME one-shot send/stream request the Send button
    // does, so Enter sends like every chat app. Shift+Enter is NOT a newline
    // here (single-line composer); plain Enter = send.
    //
    // addComponentIfMissing means the listener attached on some early frame
    // is the one that runs forever. Anything it captures is frozen at that
    // moment — and on the frames right after launch there is no open
    // session, so a captured `kickoff` was baked in as TRUE and Enter
    // started a new conversation for the rest of the process even with a
    // thread open (the Send button, recomputed every frame, replied
    // correctly — so the two did different things). The same freeze applied
    // to the &replyDraft pointer, which would clear whichever thread's
    // draft happened to be current when the field was born.
    //
    // So the listener decides nothing: it parks the text on the app and the
    // per-frame code above routes it.
    //
    // The send KEY is the same trap one turn further on. Which keystroke
    // sends is a setting the user can change between one Enter and the
    // next, so the listener must not test it either — nor may it empty the
    // field, because emptying it IS the decision that the text was sent.
    // It reports two facts, the text and whether Cmd was held, and the
    // router above applies hanabi::enter_sends to them.
    {
        Entity& inputEnt = inputRes.ent();
        inputEnt.addComponentIfMissing<
            afterhours::text_input::HasTextInputListener>(
            nullptr,  // on_change: not needed (imm syncs replyDraft)
            // The pane, not the target: the listener is installed once
            // for the widget's life and the pane's thread changes under
            // it, so the target is resolved at the moment of the send.
            [appPtr = &app, paneIndex](Entity& e) {
                if (appPtr->enterConsumedBySend) {
                    appPtr->enterConsumedBySend = false;
                    return;
                }
                hanabi::send_diag::mark("enter");
                // Read the CURRENT field text off the input state (the most
                // up-to-date value, incl. the char typed just before Enter).
                std::string text;
                if (e.has<afterhours::text_input::HasTextAreaState>())
                    text = e.get<afterhours::text_input::HasTextAreaState>()
                               .text();
                // Trim trailing whitespace/newline the Enter may leave.
                while (!text.empty() &&
                       (text.back() == '\n' || text.back() == '\r' ||
                        text.back() == ' '))
                    text.pop_back();
                // An empty box still submits: attachments alone are
                // content, and Return with nothing staged delivers
                // the queue. The router decides which.
                AppComponent::ComposerSubmission submitted;
                submitted.message = snapshot_composer_message(
                    *appPtr, std::move(text),
                    appPtr->composer_target_for(paneIndex));
                const hanabi::return_keys::Modifiers mods =
                    hanabi::return_keys::current();
                submitted.withCmd = mods.cmd;
                submitted.withShift = mods.shift;
                submitted.withOption = mods.option;
                if (Settings::get().get_send_chords())
                    submitted.chord = hanabi::send_chords::classify(
                        mods.cmd_or_ctrl(), mods.shift, mods.option);
                if (std::getenv("HANABI_DUMP"))
                    std::fprintf(stderr,
                            "composer submit: chords=%d cmd=%d ctrl=%d opt=%d shift=%d chord=%d\n",
                            Settings::get().get_send_chords() ? 1 : 0,
                            mods.cmd ? 1 : 0, mods.ctrl ? 1 : 0,
                            mods.option ? 1 : 0, mods.shift ? 1 : 0,
                            static_cast<int>(submitted.chord));
                appPtr->composerSubmit = std::move(submitted);
            });
    }

    // Send affordance. Enabled (clickable) when the backend supports
    // replies and the draft has text; otherwise disabled-styled.
    //
    // The reference app's is a 19px CIRCLE with an up-arrow and no word on it, so
    // that is the shape here: a square button with a 9.5px corner radius
    // and the arrow DRAWN (Roboto has no U+2191 and a missing codepoint
    // paints nothing — gap #48; see hanabi::glyph::arrow_up).
    //
    // STEER IS A MARK, NOT A WORD (the owner: "the steer button should be an
    // icon"). It used to be the one state that widened this button into a
    // 78x32 pill reading "Steer", on the argument that a drawn arrow
    // cannot tell you the verb changed. The argument was right about the
    // verb and wrong about where the verb has to live: the composer's own
    // status caption already reads "Enter to steer" the moment there is
    // text to send, six lines above the button, in words -- and the button
    // is only pressable when there IS text, so the caption is present
    // exactly when the mark is live. The name is in the frame; it does not
    // also have to be in the control.
    //
    // Which matters because of gap #112: afterhours has no tooltip and no
    // accessible name, so an icon-only button is unlabelled in every
    // sense, and the honest way to add one is a neighbouring string rather
    // than a pill. tests/ui/steer_is_an_icon_with_a_name.e2e pins both
    // halves so a later change cannot quietly drop the caption and leave a
    // nameless glyph.
    //
    // In-flight keeps the pill. Its label is an ellipsis, which is not a
    // verb and not a name -- it is "wait" -- and a 78px box of nothing-
    // to-press reads as disabled in a way a small circle does not.
    const char* sendLabel = "";
    // A frozen thread is often a RUNNING one, so the button would draw the
    // steer mark: an invitation to steer an agent that cannot be reached.
    // The plain arrow, disabled, is the honest face.
    const bool steerIcon = steerMode && !brake.refuses_input;
    // Send, or stop, or wait -- one button (the reference's sendButton). STOP
    // when the agent is running and nothing is staged to send instead
    // (`session.running && !hasContent`), on a backend that has the bare
    // interrupt; it draws in the text ink over the text colour's fill
    // (stop.circle.fill), not the accent, because stopping is not a
    // commit. With text staged the button is Send-as-steer again. While
    // the stop is on the wire the slot shows the ring (ProgressView).
    const bool showsStop = (steerIcon || streamingHere) && !hasContent &&
                           !targetKickoff && composerOwner &&
                           composerOwner->supports_interrupt();
    const bool stopping = app.interruptPending;
    if (stopBeside) {
        auto stopBtn = button(ctx, mk(rightMeta.ent(), 30),
            ComponentConfig{}
                .with_label("")
                .with_size(ComponentSize{pixels(sendW), pixels(sendH)})
                .with_margin(Margin{.left = pixels(6)})
                .with_custom_background(theme::highlight_fill())
                .with_custom_hover_bg(theme::highlight_hover())
                .with_custom_text_color(theme::window_bg())
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(kSendDia * 0.5f)
                .with_cursor(stopping ? afterhours::ui::CursorType::Default
                                      : afterhours::ui::CursorType::Pointer)
                .with_on_draw_fg([stopping](RectangleType rr) {
                    const theme::Color ink = theme::window_bg();
                    if (stopping)
                        afterhours::draw_ring(rr.x + rr.width * 0.5f,
                                              rr.y + rr.height * 0.5f, 2.5f,
                                              4.5f, 18, ink);
                    else
                        hanabi::glyph::stop_square(rr, ink);
                })
                .with_debug_name(cname("composer_stop")));
        if (stopBtn && !stopping && !openId.empty()) {
            app.requestInterruptId = openId;
            app.requestInterruptPane = paneIndex;
        }
    }
    if (app.escape == EscapeIntent::StopTurn && !stopping &&
        !openId.empty() && paneIndex == app.focusedPane) {
        app.requestInterruptId = openId;
        app.requestInterruptPane = paneIndex;
        app.escape = EscapeIntent::None;
    }
    const bool sendPressable = sendEnabled || (showsStop && !stopping);
    // Send's disc is the highlight fill, not the accent: it deepens to
    // 4.5:1 where a primary button goes to 5:1, which is why it's the
    // brighter of the two.
    const theme::Color sendFill =
        sendEnabled ? theme::color::to_color(theme::roles().send)
        : showsStop ? theme::highlight_fill()
                    : theme::round_icon_disabled_on(dockGround);
    auto send = button(ctx, mk(rightMeta.ent(), 31),
        ComponentConfig{}
            .with_label(sendLabel)
            .with_size(ComponentSize{pixels(sendW), pixels(sendH)})
            .with_margin(Margin{.left = pixels(6)})
            .with_custom_background(sendFill)
            .with_custom_hover_bg(sendEnabled
                                      ? theme::highlight_hover()
                                  : showsStop ? theme::text_secondary()
                                              : theme::round_icon_disabled_on(
                                                    theme::panel_bg()))
            .with_custom_text_color(sendEnabled   ? theme::on_accent()
                                    : sendPressable ? theme::window_bg()
                                                    : theme::disabled_text())
            .with_font_size(FontSize::Medium)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(kSendDia * 0.5f)
            .with_cursor(sendPressable ? afterhours::ui::CursorType::Pointer
                                       : afterhours::ui::CursorType::Default)
            .with_on_draw_fg([steerIcon, sending, sendEnabled, showsStop,
                              stopping](RectangleType rr) {
                const theme::Color ink =
                    sendEnabled ? theme::color::to_color(theme::roles().send_ink)
                    : showsStop ? theme::window_bg()
                                : theme::round_icon_disabled_glyph_on(
                                      theme::round_icon_disabled_on(theme::color::to_color(theme::roles().dock)));
                if (stopping || (sending && !sendEnabled && !showsStop)) {
                    afterhours::draw_ring(
                        rr.x + rr.width * 0.5f, rr.y + rr.height * 0.5f,
                        2.5f, 4.5f, 18, ink);
                } else if (showsStop) {
                    hanabi::glyph::stop_square(rr, ink);
                } else if (steerIcon) {
                    hanabi::glyph::steer(rr, ink);
                } else {
                    hanabi::glyph::arrow_up(rr, ink);
                }
            })
            .with_debug_name(cname("composer_send")));
    if (send && showsStop && !stopping && !openId.empty()) {
        app.requestInterruptId = openId;
        app.requestInterruptPane = paneIndex;
    }
    // A Retry presses this button. One submit path: a retry that built its
    // own outgoing message would BE a second send path, which is the thing
    // this wave exists to delete.
    const bool retryPressed = app.requestComposerRetry;
    app.requestComposerRetry = false;
    if ((send || retryPressed) && sendEnabled) {
        // A slash draft is a command, so the button carries it out rather
        // than sending the words to the agent (the Enter path above does
        // the same).
        if (history.editingQueued != 0 && app.held_edit(openId) != nullptr) {
            const std::string stashed = history.stashedDraft;
            history.editingQueued = 0;
            close_queued_edit(app, composerTarget, replyDraft, true);
            set_field(stashed);
        } else if (composerState.slashArmed &&
                   hanabi::slash::is_command_text(replyDraft) &&
                   !hanabi::slash::sends_as_text(replyDraft, slashOpen)) {
            const std::string typed = replyDraft;
            if (slashOpen) choose_slash(app.slashMenuIndex);
            else
                run_slash(hanabi::slash::parse(typed), typed,
                          composerTarget, nullptr);
        } else {
            // Kickoff (Home landing composer) starts a NEW session via
            // create_session (LoaderSystem opens it as a tab). A normal
            // composer routes through the STREAMING path when the backend
            // supports it (the mock does), so the reply fills in
            // token-by-token; otherwise fall back to the synchronous
            // one-shot path (no regression). All are one-shot flags
            // serviced by LoaderSystem; setting only one per turn keeps
            // them mutually exclusive.
            api::OutgoingMessage message = outgoing(replyDraft);
            message.apply = hanabi::send_chords::mode_from_key(
                Settings::get().get_apply_mode());
            remember_composer_snapshot(message);
            consume_composer_snapshot(message);
            if (targetKickoff)
                app.request_kickoff(std::move(message));
            else
                dispatch_message(app, std::move(message));
            // The FIELD, not just the app-side draft: the text area owns
            // its own storage and re-reads this string only when the
            // widget is rebuilt from a different value, so clearing the
            // draft alone left the sent words sitting in the composer --
            // the message went, the text stayed, and pressing Send again
            // sent it twice. Enter always went through the submit path,
            // which does this (clearFieldAfterSubmit); the button did not.
            set_field("");
            // The restored text has been handed back to the send path, so
            // the notice and its Retry have done their job.
            if (restoreHere) app.composerRestore.clear();
        }
    }

    // The menu itself, drawn ABOVE the strip: the composer is pinned to
    // the bottom of the window, so a dropdown "below the input" would be
    // off-screen. A sibling of the composer bar under the same uiRoot
    // parent, in the same screen coordinates, on a layer over it.
    app.serverDrafts.open = false;  // /draft is retired; see its row
    if (slashOpen && absX >= 0.0f && absY >= 0.0f) {
        // The one autocomplete popover: 26 rows, at most eight plus
        // headings, 12 content inset, keycap footer.
        constexpr float kRowH = 26.0f;
        const int visible = std::min(slashCount, 8);
        const int firstRow = std::clamp(app.slashMenuIndex - 3, 0,
                                        std::max(0, slashCount - 8));
        const auto inWindow = [&](int i) { return i >= firstRow && i < firstRow + visible; };
        // Ranked output has no headings. A typed /draft exactly is the
        // one sectioned output, so its visible groups get theirs.
        const auto headingAt = [&](int i) {
            if (!draftSections || i < firstRow || i >= firstRow + visible ||
                i >= static_cast<int>(menuRows.size()))
                return false;
            return i == firstRow ||
                   menuRows[static_cast<std::size_t>(i)].kind !=
                       menuRows[static_cast<std::size_t>(i - 1)].kind;
        };
        int headings = 0;
        for (int i = firstRow; i < firstRow + visible; ++i) headings += headingAt(i);
        const float menuH = 4.0f + kRowH * visible + 20.0f * headings + 4.0f + 26.0f;
        const float menuW = std::min(paneW, std::max(440.0f, paneW - 14.0f));
        const float menuX = absX + std::clamp(14.0f, 0.0f, std::max(0.0f, paneW - menuW));
        auto menuConfig = hanabi::surface::menu(menuW, menuH, 12);
        menuConfig.with_custom_background(theme::surface())
            .with_border(theme::hairline_on(theme::surface()), pixels(1.0f))
            .with_absolute_position()
            .with_translate(menuX, absY - menuH - 6.0f)
            .with_debug_name("slash_menu");
        auto menu = div(ctx, mk(parent, 3100), menuConfig);
        const auto heading = [&](int id, const char* text) {
            div(ctx, mk(menu.ent(), id),
                ComponentConfig{}
                    .with_label(text)
                    .with_size(ComponentSize{pixels(menuW - 8.0f), pixels(20)})
                    // The rows' command margin plus the inset that
                    // command label then takes.
                    .with_text_inset(hanabi::slash_row::kPad +
                                         afterhours::ui::kTextInset,
                                     afterhours::ui::kTextInset)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f).with_render_layer(13)
                    .with_debug_name("slash_heading"));
        };
        for (std::size_t i = 0; i < menuRows.size(); ++i) {
            if (!inWindow(static_cast<int>(i))) continue;
            const auto& r = menuRows[i];
            if (headingAt(static_cast<int>(i)))
                heading(900 + static_cast<int>(r.kind),
                        hanabi::slash_rank::heading(r.kind));
            using Kind = hanabi::slash_rank::Kind;
            std::string command =
                r.kind == Kind::SavedDrafts ? "Drafts"
                : skillSpan && r.kind == Kind::Skill ? "$" + r.name
                                                     : "/" + r.name;
            if (!r.hint.empty()) command += " " + r.hint;
            const bool selected = static_cast<int>(i) == app.slashMenuIndex;
            auto rowConfig =
                hanabi::surface::option_row(menuW - 8.0f, kRowH, selected, 13,
                                            theme::surface())

                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("slash_item_" + std::to_string(i));
            if (!r.unavailable.empty()) rowConfig.with_opacity(0.55f);
            auto row = button(ctx, mk(menu.ent(), static_cast<int>(i)), rowConfig);
            hanabi::slash_row::Slots slot;
            // The content box, not the row: the button's own padding
            // and the left pad come off first, then the badge, then
            // the command, and the blurb takes what's left.
            const float avail = std::max(
                0.0f, menuW - 8.0f - hanabi::slash_row::kRowInset -
                          hanabi::slash_row::kPad);
            slot.status = r.badge.empty() ? 0.0f : std::min(64.0f, avail * 0.34f);
            slot.command = std::min(
                {theme::text_px(command, theme::type::SM) + 16.0f,
                 avail * 0.48f, avail - slot.status});
            slot.blurb = std::max(0.0f, avail - slot.command - slot.status);
            const std::string commandName =
                r.kind == Kind::Template ? "slash_template_" + r.name
                : r.kind == Kind::Skill
                      ? "slash_skill_" + (r.value.empty() ? r.name : r.value)
                : r.kind == Kind::WorkspaceCommand ? "slash_workspace_" + r.name
                : r.kind == Kind::SavedDrafts ? "slash_saved_drafts"
                                               : "slash_command_" + std::to_string(i);
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(command)
                    .with_size(ComponentSize{pixels(slot.command), pixels(20)})
                    .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name(commandName));
            if (slot.blurb > 0.0f)
                div(ctx, mk(row.ent(), 2),
                    ComponentConfig{}
                        .with_label(r.detail)
                        .with_size(ComponentSize{pixels(slot.blurb), pixels(20)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("slash_blurb_" + std::to_string(i)));
            if (slot.status > 0.0f)
                div(ctx, mk(row.ent(), 3),
                    ComponentConfig{}
                        .with_label(r.badge)
                        .with_size(ComponentSize{pixels(slot.status), pixels(20)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::MICRO)
                        .with_alignment(TextAlignment::Right)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name(r.unavailable.empty()
                                             ? "slash_badge_" + std::to_string(i)
                                             : "slash_unavailable_" + std::to_string(i)));
            if (row) choose_slash(static_cast<int>(i));
        }
        // The THREAD rows: the name, and on the right what tells two
        // names apart -- Archived, the age, a check when this draft
        // already points there.
        for (size_t k = 0; k < mentionRows.size(); ++k) {
            if (!inWindow(static_cast<int>(menuRows.size() + k))) continue;
            const auto& m = mentionRows[k];
            const size_t i = menuRows.size() + k;
            const bool selected = static_cast<int>(i) == app.slashMenuIndex;
            auto row = button(
                ctx, mk(menu.ent(), static_cast<int>(i)),
                hanabi::surface::option_row(menuW - 8.0f, kRowH, selected, 13, theme::surface())

                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_debug_name("mention_item_" + std::to_string(k)));
            std::string tail;
            if (m.space) tail += "Space";
            if (m.archived) tail += "Archived  ";
            if (!m.space) tail += fmtutil::relative_time(m.updated_at);
            if (m.alreadyNamed) tail += "  \xe2\x9c\x93";
            // The slash rows' own budget: the button's padding and the
            // left pad come off first, the tail keeps a share rather
            // than a fixed 120 a narrow menu hasn't got, and the title
            // takes the rest. No floor under the title -- a floor wider
            // than the room is what painted the tail outside.
            const float avail = std::max(
                0.0f, menuW - 8.0f - hanabi::slash_row::kRowInset -
                          hanabi::slash_row::kPad);
            const float kTailW = std::min(120.0f, avail * 0.40f);
            const float titleW = std::max(0.0f, avail - kTailW);
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(m.title)
                    .with_size(ComponentSize{pixels(titleW), pixels(20)})
                    .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("mention_title_" + std::to_string(k)));
            div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(tail)
                    .with_size(ComponentSize{pixels(kTailW), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Right)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("mention_tail_" + std::to_string(k)));
            if (row) choose_slash(static_cast<int>(i));
        }
        {
            auto foot = div(ctx, mk(menu.ent(), 910),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(menuW - 8.0f), pixels(26)})
                    .with_margin(Margin{.top = pixels(4), .left = pixels(-4)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.left = pixels(12), .right = pixels(12)})
                    .with_border_top(theme::hairline_on(theme::surface()), pixels(1.0f))
                    .with_transparent_bg().with_roundness(0.0f).with_render_layer(13)
                    .with_debug_name("slash_footer"));
            const auto hint = [&](int id, const char* cap, const char* word) {
                const float capW = theme::text_px_mono(cap, theme::type::code_chrome_points(12.0f)) + 10.0f;
                div(ctx, mk(foot.ent(), id),
                    ComponentConfig{}
                        .with_label(cap)
                        .with_size(ComponentSize{pixels(capW), pixels(18)})
                        .with_margin(Margin{.left = pixels(id == 1 ? 0.0f : 14.0f)})
                        .with_custom_background(theme::over_opacity(
                            theme::roles().stamp, theme::surface(), 0.12))
                        .with_border(theme::over_opacity(theme::roles().stamp, theme::surface(), 0.40),
                                     pixels(1.0f))
                        .with_custom_text_color(theme::text_secondary())
                        .with_font("mono", theme::type::code_chrome_points(12.0f))
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_corner_radius(4.0f).with_render_layer(13)
                        .with_debug_name("slash_keycap"));
                div(ctx, mk(foot.ent(), id + 10),
                    ComponentConfig{}
                        .with_label(word)
                        .with_size(ComponentSize{pixels(theme::text_px(word, theme::type::CHROME_BODY) + 8.0f), pixels(18)})
                        .with_margin(Margin{.left = pixels(5)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::CHROME_BODY)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f).with_render_layer(13)
                        .with_debug_name("slash_hint"));
            };
            // The three hints need roughly 200; a menu narrower than
            // that keeps the one a person needs to leave.
            if (menuW >= 220.0f) {
                hint(1, "\xe2\x86\x91\xe2\x86\x93", "move");
                hint(2, "\xe2\x86\xa9", "choose");
            }
            hint(3, "esc", "close");
        }
    }
    if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>())
        replyDraft = inputRes.ent()
                         .get<afterhours::text_input::HasTextAreaState>()
                         .text();
    // History, a template or a restored edit can put a key in the
    // field after the pass above. Nothing reaches the draft file
    // without this last look.
    if (quarantine_reply()) set_field(replyDraft);
    if (!draftKey.empty() &&
        (replyDraft != composerState.persistedReplyDraft ||
         composerState.attachments != composerState.persistedAttachments)) {
        api::disk_cache::save_draft_state_async(
            persistedDraftKey,
            api::disk_cache::Draft{replyDraft, composerState.attachments});
        composerState.persistedReplyDraft = replyDraft;
        composerState.persistedAttachments = composerState.attachments;
    }
    composerState.lastSlashDraft = replyDraft;

}

}  // namespace ecs
