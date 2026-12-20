#pragma once

#include <deque>
#include <memory>
#include "../api/artifact_policy.h"
#include "../api/shortcode.h"
#include "../ui/md_image.h"
#include "../api/agentcloud_hosts.h"
#include "../ui/reading_column.h"
#include "../ui/code_wrap.h"
#include "../ui/md_table_align.h"
#include "../ui/selection_quote.h"
#include "../api/list_failure.h"
#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <branding.h>

// Renders the main pane (right of the sidebar, below the tab strip). Dispatches
// on AppComponent::view: the smart views (Home / Blocked / Review / Starred)
// are digest lists over the thread set; Chat renders the active tab's
// transcript as message bubbles.

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../ui/md_list_gap.h"
#include "../ui/work_stretch.h"
#include "../ui/audio_player.h"
#include "../api/ask_file.h"
#include "../api/attachments.h"
#include "../api/compaction.h"
#include "../api/tool_kinds.h"
#include "../api/notice_kinds.h"
#include "../api/disk_cache.h"
#include "../test_hooks.h"
#include "../native_extras.h"
#include "../util/capture_clock.h"
#include "../util/diff.h"
#include "../util/format.h"
#include "../util/ellipsize.h"
#include "../util/textscan.h"
#include "../ui/harness_names.h"
#include "../ui/thinking_tags.h"
#include "../ui/thinking_elapsed.h"
#include "../ui/run_outcome_label.h"
#include "../ui/tool_pace.h"
#include "element_renderer.h"
#include "keyboard_focus.h"
#include "digest_layout.h"
#include "home_buckets.h"
#include "background_pane.h"
#include "pane_geometry.h"
#include "pane_layout.h"
#include "pane_state.h"
#include "thread_model.h"
#include "../util/prof.h"
#include "../util/text_cache.h"
#include "../api/element_rows.h"
#include "../util/wrap_count.h"
#include "transcript_ledger.h"
#include "transcript_render_cache.h"
#include "composer_strip.h"
#include "surface_tabs.h"
#include "../ui/accessibility.h"
#include "../ui/act_on_press.h"
#include "../ui/control_state.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/slash_row.h"
#include "../ui/edged_field.h"
#include "../ui/field_chrome.h"
#include "../ui/find_highlight.h"
#include "../ui/find_nav.h"
#include "../ui/link_detect.h"
#include "../ui/inline_math.h"
#include "../ui/display_math.h"
#include "../ui/md_spans.h"
#include "../ui/minimap.h"
#include "../ui/find_operators.h"
#include "../ui/reply_quote.h"
#include "../ui/text_select.h"
#include "../ui/inline_image.h"
#include "../ui/slash_commands.h"
#include "../ui/composer_templates.h"
#include "../ui/thread_mention.h"
#include "../ui/scroll_memory.h"
#include "scroll_keep.h"
#include "../api/session_changes.h"
#include "../ui/syntax_highlighter.h"
#include "../ui/model_menu.h"
#include "../ui/effort_menu.h"
#include "../ui/fold_menu.h"
#include "../ui/measure_probe.h"
#include "../ui/secondary_surface.h"
#include "../keys.h"
#include "../settings.h"
#include "line_draw_state.h"
#include "../line_spacing.h"
#include "../ui/chart_spec.h"
#include "../text_zoom.h"
#include "text_edit_actions.h"
#include "ui_imports.h"
#include "../ui/context_menu.h"
#include "../ui/transcript_copy.h"
#include "../ui/share.h"
#include "../ui/send_chords.h"
#include "../ui/changed_files.h"
#include "../ui/unified_diff.h"
#include "../ui/md_table_ops.h"
#include "../ui/read_cursor.h"
#include "../ui/slash_extras.h"
#include "../ui/session_theme.h"
#include "../util/switch_probe.h"
#include "../util/clipboard.h"
#include "pointer_state_system.h"

#include <afterhours/src/plugins/clipboard.h>

namespace ecs {

namespace find_ops = hanabi::find_ops;

struct MainPaneSystem : afterhours::System<UIContext<InputAction>> {
    // The most cards any ONE Home section renders. See the note at the
    // sections themselves; the value is Recent's original cap, shared so the
    // four sections cannot drift apart again.
    static constexpr size_t kMaxSection = 20;
    static constexpr float kPageHeaderH = 46.0f;

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override {
        hanabi::audio::advance(dt);
        {
            // MM3 faces' clock and motion gates (ui/status_mark.h).
            auto& mo = hanabi::status_mark::mm3_motion();
            hanabi::status_mark::mm3_advance(dt);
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
        const bool splitView = app->view == SmartView::Chat &&
                               app->splitOpen &&
                               split_fits(r.width - kDividerW);
        const float contentH =
            r.height + (splitView ? layout->composer.height : 0.0f);

        auto panelCfg = ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(contentH)})
                .with_absolute_position()
                .with_translate(r.x, r.y)
                .with_custom_background(theme::chrome::content())
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_roundness(0.0f)
                .with_render_layer(1)
                .with_debug_name("main_pane");
        if (const auto preset = background_pane::preset();
            preset != hanabi::background::Preset::Off && app->view == SmartView::Chat) {
            const Pane& fp = app->pane();
            const bool running = fp.openSession &&
                                 fp.openSession->summary.state == api::ThreadState::Running;
            const bool attention = fp.openSession &&
                                   fp.openSession->summary.state == api::ThreadState::Attention;
            const bool toolActive = fp.openSession && !fp.openSession->messages.empty() &&
                                    fp.openSession->messages.back().role == api::Role::Tool &&
                                    app->sending_for(fp.selectedId);
            const auto& mo = hanabi::status_mark::mm3_motion();
            const auto u = background_pane::uniforms(
                LayoutComponent::Rect{r.x, r.y, r.width, contentH}, ctx.mouse.pos.x,
                ctx.mouse.pos.y, mo.appActive, mo.reduceMotion, running ? 1 : attention ? 2 : 0,
                toolActive, app->sending_for(fp.selectedId) ? 1.0f : 0.0f, 0.0f,
                fp.selectedId, attention ? 1.0f : 0.0f);
            const auto scene = hanabi::background::scene_for(preset, u);
            const theme::Color base = theme::chrome::content();
            const float scrim = hanabi::background::scrim_alpha(
                hanabi::background::dim_from_key(Settings::get().get_background_dim()));
            panelCfg.with_transparent_bg().with_on_draw_bg(
                [scene, base, scrim](RectangleType rect) {
                    background_pane::draw(rect, scene, base, scrim);
                });
        }
        auto panel = div(ctx, mk(uiRoot, 2000), panelCfg);

        // The composer ALWAYS renders (Gabe: "it should just always render …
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
        float attachH = attachments_h(*app);
        size_t splitRows = 1;
        if (splitView) {
            attachH = 0.0f;
            for (int i = 0; i < paneCount; ++i) {
                attachH = std::max(attachH, attachments_h(*app, app->composer_target_for(i)));
                splitRows = std::max(splitRows, composerRows_[static_cast<size_t>(i)]);
            }
        }
        const size_t rows = splitView
                                ? splitRows
                                : composerRows_[static_cast<size_t>(
                                      app->clamp_pane(app->focusedPane))];
        app->lastComposerChromeH = kComposerBaseH + attachH +
                                   composer_extra_h(rows);
        // Settings is a tab, and a tab showing Settings has no composer:
        // there is nothing to write to. The row's height goes to zero so the
        // pane owns the whole content area, exactly as any other tab's
        // content would.
        // Which pane, if any, is showing the Settings surface -- either of
        // them, in a split. -1 for none.
        const int settingsPane = [&]() -> int {
            if (app->view != SmartView::Chat) return -1;
            if (splitView) {
                for (int i = 0; i < paneCount; ++i)
                    if (model::is_settings_tab(app->panes[static_cast<std::size_t>(i)].selectedId))
                        return i;
                return -1;
            }
            return model::is_settings_tab(app->pane().selectedId)
                       ? app->clamp_pane(app->focusedPane)
                       : -1;
        }();
        const bool settingsTab = settingsPane >= 0 && !splitView;
        // Any reserved pane has nothing to write to, not just Settings.
        const bool reservedTab = !splitView && app->view == SmartView::Chat &&
                                 model::is_reserved_tab(app->pane().selectedId);
        app->showSettings = settingsPane >= 0;
        if (settingsPane < 0) app->settingsHostW = 0.0f;
        layout->composerHeight =
            reservedTab ? 0.0f
                        : app->lastComposerChromeH + ask_card_h(*app);
        // Reply mode iff a real thread is open in Chat; otherwise kickoff (start
        // a new session). Split view still replies to its primary open thread.
        // A pane showing a SURFACE is neither a reply nor a kickoff: it has
        // no openSession, so this rule alone called it kickoff, and every
        // path that asks "what is the composer aimed at" -- a dropped file,
        // a keystroke with no field focused -- would quietly aim at the
        // new-thread composer instead of refusing. Said here once, rather
        // than left to the two places that skip the draw.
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

        switch (app->view) {
            case SmartView::Chat:
                if (splitView) {
                    render_split(ctx, content.ent(), *app, r.width, contentH,
                                 layout->composer.height);
                } else if (settingsTab) {
                    // The settings pane draws itself (settings_system.h); it
                    // is handed this pane's rect and fills it. Nothing else
                    // goes in the content area -- no transcript behind it,
                    // no scrim over the window: it is the tab's content.
                    app->settingsHostX = r.x;
                    app->settingsHostY = r.y;
                    app->settingsHostW = r.width;
                    app->settingsHostH = contentH;
                } else {
                    render_transcript(ctx, content.ent(), *app, app->pane(),
                                      r.width, contentH);
                }
                break;
            case SmartView::Home:
                render_home(ctx, content.ent(), *app, r.width, contentH);
                break;
            case SmartView::Blocked:
                render_digest(ctx, content.ent(), *app, "Blocked on you",
                              r.width, contentH, ecs::model::in_blocked_view,
                              "Nothing is waiting on you. \xf0\x9f\x8e\x89");
                break;
            case SmartView::Review:
                render_digest(ctx, content.ent(), *app, "Ready for review",
                              r.width, contentH, ecs::model::in_review_view,
                              "No threads are ready for review yet.");
                break;
            case SmartView::Starred:
                // Where the pins live, when that is not simply "synced"
                // (api/pins_wire.h; the reference's Pinned sync note).
                digestNote_ = app->pinSync.note().value_or(std::string());
                render_digest(ctx, content.ent(), *app, "Pinned", r.width,
                              contentH, ecs::model::in_starred_view,
                              "No starred conversations. Star a thread to pin "
                              "it here.");
                digestNote_.clear();
                break;
            case SmartView::Archived:
                render_digest(ctx, content.ent(), *app, "Archived", r.width,
                              contentH, ecs::model::in_archived_view,
                              "No archived conversations. Sending a message to "
                              "an archived thread unarchives it.");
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
            const auto& cr = layout->composer;
            model::CaretYield::ReconcileInputs yieldIn;
            yieldIn.splitView = splitView;
            yieldIn.settingsPane = settingsPane;
            yieldIn.settingsTab = settingsTab;
            yieldIn.focusedPane = app->clamp_pane(app->focusedPane);
            yieldIn.focusIdAtStart = static_cast<long long>(ctx.focus_id);
            yieldIn.composerOwnsInput = model::composer_holds_keyboard(app->keyboardClaim);
            yieldIn.paneCount = static_cast<int>(app->panes.size());
            for (int i = 0; i < yieldIn.paneCount; ++i)
                yieldIn.ids[static_cast<size_t>(i)] = composerIdsLast_[static_cast<size_t>(i)];
            composerYield_.reconcile(yieldIn);
            // In split view the composer belongs to the FOCUSED pane, and it
            // sits UNDER that pane: full-width under two panes gave no clue
            // which conversation you were typing into, and a composer nailed
            // to the left pane meant the right one could never be replied to.
            if (splitView) {
                // One composer UNDER EACH pane (the reference draws one per
                // pane): each targets its own pane's thread and keeps its own
                // draft; the focused pane's is the active one.
                // The ask card is drawn by the focused pane's composer only,
                // and the row is sized for it; the other pane's composer is
                // that much shorter and sits at the bottom, not floating at
                // the row's top with the card's space empty beneath it.
                const float askH = ask_card_h(*app);
                for (int i = 0; i < paneCount; ++i) {
                    // No composer over a surface: there is nothing to write
                    // to, and its pane gives the row's height back.
                    if (i == settingsPane ||
                        model::is_reserved_tab(app->panes[static_cast<std::size_t>(i)].selectedId))
                        continue;
                    const RectangleType pr = pane_screen_rect(*app, i);
                    const bool focusedHere = i == app->clamp_pane(app->focusedPane);
                    const float ownH = focusedHere ? cr.height : cr.height - askH;
                    render_composer(ctx, uiRoot, *app, i, pr.width, ownH,
                                    composerKickoff, pr.x,
                                    cr.y + (cr.height - ownH));
                }
            } else if (!reservedTab) {
                render_composer(ctx, uiRoot, *app, app->focusedPane, cr.width,
                                cr.height, composerKickoff, cr.x, cr.y);
            }
        }
        render_message_menu(ctx, uiRoot, *app);
    }

  private:
    // The one AppComponent (transcript render needs it for expand/fold state).
    static AppComponent* app_singleton() {
        // The AppComponent is a process-lifetime singleton entity, so its
        // address is stable — cache it after the first resolve instead of
        // running an EntityQuery on every call. This function is hit MANY times
        // per frame (measured(), is_folded(), tool rows, per message), and the
        // query showed up as avoidable per-frame cost (REFACTOR_REVIEW #3).
        static AppComponent* cached = nullptr;
        if (cached != nullptr) return cached;
        auto q = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<AppComponent>()
                     .gen();
        cached = q.empty() ? nullptr : &q[0].get().get<AppComponent>();
        return cached;
    }

    // ---- Which pane is being built right now -------------------------------
    // Everything down to the per-message painters takes `Pane&` explicitly.
    // The five leaves below the message loop (live_query, paint_query_for,
    // fold_mode and the two that call them) do not: they are reached fifteen
    // signatures deep, and every one of them ALREADY reached for a global --
    // app_singleton() -- to answer the same question. So the global they reach
    // for is narrowed rather than added to: not "the app", but "the pane whose
    // transcript this build pass is painting".
    //
    // It is a CURSOR over the build, not state. It is set by a scoped guard at
    // the top of render_transcript and restored when that pane's build
    // returns, nothing written through it outlives the frame, and -- unlike
    // the openSession swap it replaces -- an early return in the middle of a
    // pane cannot leave one pane's session parked in the other pane's field.
    //
    // Null outside a transcript build (the composer strip, the popovers), and
    // there "the pane" means the focused one, which is what painting_pane
    // falls back to.
    static Pane*& building_pane() {
        static Pane* p = nullptr;
        return p;
    }
    struct PaneBuildScope {
        Pane* prev;
        explicit PaneBuildScope(Pane& p) : prev(building_pane()) {
            building_pane() = &p;
        }
        ~PaneBuildScope() { building_pane() = prev; }
        PaneBuildScope(const PaneBuildScope&) = delete;
        void operator=(const PaneBuildScope&) = delete;
    };
    // Which of the app's panes this is. The Pane is handed around by
    // reference, and the ONE thing a reference cannot answer is "which one of
    // the two are you" -- which the per-pane widget names and the per-pane
    // memory keys both have to know.
    static int pane_index(const AppComponent& app, const Pane& pane) {
        for (std::size_t i = 1; i < app.panes.size(); ++i)
            if (&pane == &app.panes[i]) return static_cast<int>(i);
        return 0;
    }

    // ---- Per-pane widget names (afterhours_gaps.md #147) -------------------
    // A scroll view is reachable from outside this app ONLY by its debug name
    // (src/util/soak.h, scroll_named), so with two panes on screen a name that
    // used to identify one widget identifies two and the driver gets whichever
    // the entity walk reaches first. Pane 0 keeps the name it has always had,
    // so every existing driver, gate and assertion addresses exactly what it
    // addressed before; pane 1 gets its own.
    //
    // A static table returned BY REFERENCE rather than two literals at the
    // call site. Both names are inside libc++'s 22-character small-string
    // buffer (measured: capacity 22, heap allocation starts at 23), so this
    // saves no allocation and is not claimed to -- it is here so the two
    // spellings sit next to each other, one line apart, instead of at two
    // ends of an 8,800-line file where they can drift.
    static const std::string& scroll_name(int paneIndex) {
        static const std::array<std::string, model::kMaxPanes> kNames = [] {
            std::array<std::string, model::kMaxPanes> names;
            names[0] = "transcript_scroll";
            for (int i = 1; i < model::kMaxPanes; ++i)
                names[static_cast<std::size_t>(i)] = "transcript_scroll_" + std::to_string(i + 1);
            return names;
        }();
        return kNames[static_cast<std::size_t>(std::clamp(paneIndex, 0, model::kMaxPanes - 1))];
    }

    static Pane* painting_pane() {
        if (Pane* p = building_pane()) return p;
        AppComponent* app = app_singleton();
        return app == nullptr ? nullptr : &app->pane();
    }

    static void header(UIContext<InputAction>& ctx, Entity& parent,
                       const std::string& title, const std::string& sub,
                       float titlePx = theme::type::LG) {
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

    // Top-of-transcript "loading older messages" pill: a small accent ring +
    // caption in a rounded chip, horizontally centered near the top of the
    // pane. Overlay (absolute on the parent) so it floats over the content
    // without shifting it. topY = y of the pill's top edge within the pane.
    static void loading_older_pill(UIContext<InputAction>& ctx, Entity& parent,
                                   float paneW, float topY) {
        const float w = 190.0f, h = 30.0f;
        const float x = (paneW - w) * 0.5f;
        auto pill = div(ctx, mk(parent, 7400),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_absolute_position()
                .with_translate(x, topY)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_padding(Padding{.right = pixels(12), .left = pixels(12)})
                .with_custom_background(theme::over(theme::panel_bg_2(),
                                                    theme::panel_bg()))
                .with_border(theme::border(), pixels(1.0f))
                .with_roundness(0.5f)
                .with_render_layer(9)
                .with_debug_name("loading_older_pill"));
        div(ctx, mk(pill.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(14), pixels(14)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(8)})
                .with_on_draw_fg([](RectangleType r) {
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    afterhours::draw_ring(cx, cy, 4.5f, 6.5f, 24,
                                          theme::accent());
                })
                .with_render_layer(9)
                .with_debug_name("loading_older_ring"));
        div(ctx, mk(pill.ent(), 2),
            ComponentConfig{}
                .with_label("Loading older messages\xe2\x80\xa6")
                .with_size(ComponentSize{children(), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_debug_name("loading_older_txt"));
    }

    // Top-of-transcript "loading older" pill placement mirror lives above; the
    // jump-to-bottom button:
    // Floating "jump to bottom" button: a small circular down-chevron pinned
    // to the bottom-right of the transcript pane (just above the composer),
    // shown only when the user has scrolled up. Clicking snaps the transcript
    // scroll to the newest message (sets the scroll entity's offset to its
    // content end). paneBottomY = the y of the transcript scroll's bottom edge.
    static void jump_to_bottom_button(UIContext<InputAction>& ctx,
                                      Entity& parent, Entity& scrollEnt,
                                      AppComponent& app, Pane& pane,
                                      float paneW, float paneBottomY) {
        const float d = 30.0f;
        const float bx = paneW - d - 20.0f;   // right inset
        const float by = paneBottomY - d - 14.0f;  // sit above the composer
        auto btn = button(ctx, mk(parent, 7300),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(d), pixels(d)})
                .with_absolute_position()
                .with_translate(bx, by)
                .with_custom_background(theme::over(theme::panel_bg_2(),
                                                    theme::panel_bg()))
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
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
            sv.scroll_offset.y = 1e9f;
            hanabi::set_scroll_target_y(sv, 1e9f);  // sync (smooth-scroll patch)
            sv.clamp_scroll();
            model::FollowMemory& latch = seeded_latch(model::pane_states().touch(
                model::pane_key(pane_index(app, pane), pane.openSession->summary.id)));
            model::note_follow_pinned(latch, sv.scroll_offset.y,
                                      sv.scroll_target.y);
            app.focusedPane = pane_index(app, pane);
        }
    }

    // Centered "loading this thread" spinner: a small accent ring + caption.
    // Shown when the transcript is fetching a DIFFERENT thread than what's
    // currently displayed (a fresh switch), so the UI stays interactive with a
    // clear indicator instead of a blank/empty pane or wrong content. The
    // async loader (data layer) sets transcriptState=Loading + transcriptLoadingId
    // immediately on switch, so this paints on the very next frame while the
    // heavy fetch/parse runs on a worker (never the UI thread).
    static void loading_spinner(UIContext<InputAction>& ctx, Entity& parent,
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
                .with_label(" ")
                .with_size(ComponentSize{
                    pixels(hanabi::control::kComfortableHitTarget),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType r) {
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    afterhours::draw_ring(cx, cy, 7.0f, 9.5f, 28,
                                          theme::accent());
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

    // A pane whose surface this build cannot draw yet, or cannot draw at all.
    // The words come from the vocabulary (surface_tabs.h) so a layout from a
    // newer build, a board waiting on the catalog and an empty grid cell stay
    // three different sentences, and none of them is a blank pane.
    static void panel_placeholder(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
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

    static void note(UIContext<InputAction>& ctx, Entity& parent,
                     const std::string& text, float paneW, Pane& pane) {
        const float cardW = std::max(200.0f, paneW - 48.0f);
        auto card = div(ctx, mk(parent, 80),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(cardW), pixels(104)})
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
                .with_size(ComponentSize{percent(1.0f), pixels(24)})
                .with_transparent_bg()
                .with_custom_text_color(theme::destructive())
                .with_font_size(theme::type::LG)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("main_error_title"));
        auto details = div(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(40)})
                .with_margin(Margin{.top = pixels(6)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_debug_name("main_error_details"));
        div(ctx, mk(details.ent(), 1),
            ComponentConfig{}
                .with_label(text.empty() ? "Try again in a moment." : text)
                .with_size(ComponentSize{pixels(std::max(60.0f, cardW - 126.0f)),
                                         pixels(40)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("main_error_body"));
        auto retry = button(ctx, mk(details.ent(), 2),
            hanabi::surface::action_button(78.0f, false, 2)
                .with_label("Try again")
                .with_margin(Margin{.left = pixels(8)})
                .with_font_size(theme::type::SM)
                .with_justify_content(JustifyContent::Center)
                .with_debug_name("main_error_retry"));
        if (retry && !pane.selectedId.empty()) {
            pane.transcriptError.clear();
            pane.transcriptState = LoadState::Loading;
            pane.requestOpenId = pane.selectedId;
        }
    }

    static float refusal_banner(UIContext<InputAction>& ctx, Entity& parent,
                                const std::string& why, float paneW) {
        constexpr float kBannerH = 40.0f;
        constexpr float kBannerTop = 12.0f;
        const float cardW = std::max(200.0f, paneW - 48.0f);
        auto card = div(ctx, mk(parent, 82),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(cardW), pixels(kBannerH)})
                .with_margin(Margin{.top = pixels(kBannerTop),
                                    .right = pixels(24), .left = pixels(24)})
                .with_padding(Padding{.top = pixels(10), .left = pixels(16),
                                      .bottom = pixels(10), .right = pixels(16)})
                .with_custom_background(hanabi::surface::destructive_surface())
                .with_border(theme::destructive(), pixels(1.0f))
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("main_refusal_note"));
        auto text = div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_label(why + "  \xc2\xb7  showing the last copy hanabi saved")
                .with_size(ComponentSize{percent(1.0f), pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(theme::destructive())
                .with_font_size(theme::type::SM)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("main_refusal_note_text"));
        hanabi::a11y::set_name(text.ent(), why, hanabi::a11y::Role::Row);
        return kBannerH + kBannerTop;
    }

    // A representative glyph (drawn shape) for a smart view's empty state.
    enum class EmptyGlyph { Check, Inbox, Star, Archive, None };
    static EmptyGlyph view_glyph(SmartView v) {
        switch (v) {
            case SmartView::Blocked:
            case SmartView::Review:  return EmptyGlyph::Check;
            case SmartView::Starred: return EmptyGlyph::Star;
            case SmartView::Archived:return EmptyGlyph::Archive;
            default:                 return EmptyGlyph::Inbox;
        }
    }
    // A polished, VERTICALLY-CENTERED empty state (a soft glyph + a message),
    // instead of a top-left note — the Apple-native "intentional empty" look.
    // Centered in the pane's usable height (paneH minus the header).
    // The thread list could not be read and there is nothing saved to show.
    void list_failure_card(UIContext<InputAction>& ctx, Entity& wrap, AppComponent& app, float w) {
        const auto v = api::list_failure::view_for(app.listError, product_branding::kAppName);
        list_extent(26.0f + 8.0f + 40.0f + 12.0f + 30.0f);
        div(ctx, mk(wrap, 820),
            ComponentConfig{}
                .with_label(v.headline)
                .with_size(ComponentSize{pixels(w), pixels(26)})
                .with_margin(Margin{.top = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::H1)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("list_failure_headline"));
        div(ctx, mk(wrap, 821),
            ComponentConfig{}
                .with_label(v.detail)
                .with_size(ComponentSize{pixels(w), pixels(40)})
                .with_margin(Margin{.top = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("list_failure_detail"));
        if (button(ctx, mk(wrap, 822),
                   ComponentConfig{}
                       .with_label("Try again")
                       .with_size(ComponentSize{pixels(110), pixels(30)})
                       .with_margin(Margin{.top = pixels(12)})
                       .with_custom_background(theme::button_primary())
                       .with_custom_text_color(theme::window_bg())
                       .with_font_size(theme::type::SM)
                       .with_corner_radius(hanabi::surface::kControlCorner)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_debug_name("list_failure_retry")))
            app.requestListRefresh = true;
    }

    static void empty_state(UIContext<InputAction>& ctx, Entity& parent,
                            EmptyGlyph glyph, const std::string& msg,
                            float paneH) {
        float colH = paneH - kPageHeaderH;
        if (colH < 80.0f) colH = 80.0f;
        auto col = div(ctx, mk(parent, 80),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(colH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("empty_state"));
        // Soft circular glyph badge.
        div(ctx, mk(col.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(46), pixels(46)})
                .with_custom_background(theme::chrome::raised())
                .with_roundness(0.5f)
                .with_margin(Margin{.bottom = pixels(14)})
                .with_on_draw_fg([glyph](RectangleType r) {
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    const theme::Color c = theme::text_faint();
                    switch (glyph) {
                        case EmptyGlyph::Check:
                            afterhours::draw_line_ex({cx - 8, cy},
                                {cx - 2, cy + 6}, 2.2f, c);
                            afterhours::draw_line_ex({cx - 2, cy + 6},
                                {cx + 9, cy - 6}, 2.2f, c);
                            break;
                        case EmptyGlyph::Star:
                            hanabi::icons::draw_at("star", cx, cy, 18.0f,
                                                   theme::text_faint());
                            break;
                        case EmptyGlyph::Archive:
                            afterhours::draw_rectangle_outline(
                                {cx - 10, cy - 7, 20, 14}, c);
                            afterhours::draw_line_ex({cx - 10, cy - 2},
                                {cx + 10, cy - 2}, 1.6f, c);
                            break;
                        default:  // includes EmptyGlyph::Inbox / None
                            afterhours::draw_rectangle_outline(
                                {cx - 10, cy - 8, 20, 16}, c);
                            break;
                    }
                })
                .with_debug_name("empty_glyph"));
        div(ctx, mk(col.ent(), 2),
            ComponentConfig{}
                .with_label(msg)
                .with_size(ComponentSize{pixels(360), pixels(40)})
                .with_transparent_bg()
                .with_custom_text_color(theme::empty_state_text())
                .with_font_size(theme::type::CHROME_BODY)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("empty_msg"));
    }

    // Content wrapper capped so the reading column stays comfortable but fills
    // more of the wide (~820px) main pane than the old 720 cap did (which left
    // a ~76px dead margin on the right). 900px keeps line lengths sane while
    // reading as an intentionally-composed column, not a half-used pane. When
    // the pane is narrower than the cap the wrap just tracks the pane width.
    // Left-aligned so it lines up with the header title's left inset (the
    // header is a separate fixed row, so left-align keeps the h1 and the card
    // column on the same left edge rather than drifting apart).
    // Shared reading-column width: the wrap caps at kCap but tracks a narrower
    // pane. Callers pass the FULL pane width; the wrap sits inside a scroll
    // padded 24px each side, so the usable inner width is paneW - 48.
    static constexpr float kWrapCap = 900.0f;
    // ONE content inset shared by the transcript header, message body, and
    // composer so their left edges line up (Apple-native: a single consistent
    // margin, not three slightly-different paddings). 24px matches the mock's
    // .hdr padding (16px 24px).
    static constexpr float kContentInset = 24.0f;
    // The composer's growth, in one place because three sizes are derived from
    // it: the strip's reserved height, the outlined box and the field.
    static constexpr float kComposerLineHPt = 21.0f;
    static double text_zoom() { return Settings::get().get_text_scale(); }
    static double side_zoom(bool user) { return Settings::get().get_side_text_scale(user); }
    static bool any_side_zoom() { return side_zoom(true) != 1.0 || side_zoom(false) != 1.0; }
    static double& side_pitch_factor() {
        static double value = 1.0;
        return value;
    }
    struct SideScale {
        float prev;
        double prevPitch;
        explicit SideScale(bool user)
            : prev(theme::type::point_scale()), prevPitch(side_pitch_factor()) {
            const double z = side_zoom(user);
            if (z != 1.0) theme::type::set_point_scale(prev * static_cast<float>(z));
            side_pitch_factor() = prevPitch * z;
        }
        ~SideScale() {
            theme::type::set_point_scale(prev);
            side_pitch_factor() = prevPitch;
        }
        SideScale(const SideScale&) = delete;
        SideScale& operator=(const SideScale&) = delete;
    };
    static float zoomed(float px) { return std::round(px * static_cast<float>(text_zoom())); }
    static float composer_line_h() { return zoomed(kComposerLineHPt); }
    static std::string zoom_key() {
        if (text_zoom() == 1.0 && !any_side_zoom() &&
            Settings::get().get_line_spacing() == hanabi::line_spacing::kDefault)
            return std::string();
        return "|z" + std::to_string(theme::type::BODY) + "/" + std::to_string(line_pitch()) + "/" +
               std::to_string(line_gap()) + "/" + std::to_string(code_line_pitch()) + "/" +
               std::to_string(Settings::get().get_line_spacing()) + "/u" +
               std::to_string(side_zoom(true)) + "/a" + std::to_string(side_zoom(false));
    }

    static constexpr size_t kComposerMaxRows = 6;
    // The outlined box at ONE row. Every reference measurement in the composer
    // band below is written against it (the box is y=884..930 on
    // ref/01_home.png), so it is the anchor and growth is added to it rather
    // than derived through the field.
    static constexpr float kComposerBoxH1 = 46.0f;

    static constexpr size_t composer_rows_clamped(size_t rows) {
        return rows < 1 ? 1 : rows > kComposerMaxRows ? kComposerMaxRows : rows;
    }
    static float composer_box_h(size_t rows) {
        return kComposerBoxH1 - kComposerLineHPt +
               static_cast<float>(composer_rows_clamped(rows)) *
                   composer_line_h();
    }
    static float composer_extra_h(size_t rows) {
        return composer_box_h(rows) - kComposerBoxH1;
    }

    // The FIELD's height, which is not the box's and is not a round number.
    //
    // text_area gives its field a fixed padding of h720(4) top and bottom --
    // a 720p-REFERENCE size, so it resolves to 4 * screenH/720 each, 5.27 at
    // this app's 949 and 4.22 at the scripted suite's 760. Its own auto-grow
    // then sizes the field `rows * line_height + kVerticalPadding` with
    // kVerticalPadding a raw `8.f` (text_area.h:21, :141). The two agree at
    // exactly one screen height, 720. Above it the field is SHORTER than the
    // padding it carries plus the lines it holds, and the last line div hangs
    // out of its own parent's content box -- 21.0 in an 18.5 box, over by 2.5,
    // which is what `make bounds-gate` caught the moment this composer became
    // a text_area. (The comment used to cite gap #309, which has never
    // existed in the ledger or the index -- at origin/main either; the
    // finding is real, the id was not.)
    //
    // So the field's height is stated here instead, with the padding resolved
    // the way the widget will actually resolve it, and with_auto_grow is not
    // used -- it would put `+ 8` back. The box above is unaffected: it stays
    // 46 at one row whatever the padding resolves to, so nothing in the
    // reference band moves.
    static float composer_field_pad() {
        float h = 720.0f;
        if (auto* pcr = afterhours::EntityHelper::get_singleton_cmp<
                afterhours::window_manager::ProvidesCurrentResolution>())
            h = static_cast<float>(pcr->current_resolution.height);
        return 8.0f * h / 720.0f;
    }
    static float composer_field_h(size_t rows) {
        return static_cast<float>(composer_rows_clamped(rows)) *
                   composer_line_h() +
               composer_field_pad();
    }
    static float wrap_width(float paneW) {
        float innerW = paneW - 48.0f;
        return innerW < kWrapCap ? innerW : kWrapCap;
    }

    static Entity& centered_wrap(UIContext<InputAction>& ctx, Entity& scroll,
                                 int id, float innerW,
                                 float cap = kWrapCap, bool center = false,
                                 float availW = 0.0f) {
        float wrapW = innerW < cap ? innerW : cap;
        (void)center;
        (void)availW;
        auto row = div(ctx, mk(scroll, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::FlexStart)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sv_center"));
        auto wrap = div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(wrapW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sv_wrap"));
        return wrap.ent();
    }

    // A one-line note under a digest's header (the Pinned view's "where your
    // pins live"); empty draws nothing. Set by the caller for one call.
    std::string digestNote_;
    static constexpr float kDigestNoteH = 22.0f;

    // ---------------- Digest views (Blocked / Review / Starred) ------------
    template <typename Pred>
    void render_digest(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, const std::string& title,
                       float paneW, float paneH, Pred pred,
                       const std::string& emptyMsg = "Nothing here right now.") {
        // Reused across frames so the collection costs no allocation once the
        // catalog has been seen at its largest. clear() keeps the capacity;
        // the old local vector malloc'd a pointer per matching session on
        // EVERY frame -- the same round trip sidebar.collect was taught to
        // stop making, one pane over.
        std::vector<const api::SessionSummary*>& rows = digestRows_;
        rows.clear();
        {
            hanabi::prof::Scope _t("digest.collect");
            hanabi::prof::AllocScope _a("digest.collect.allocs");
            for (const auto& s : app.sessions)
                if (pred(s)) rows.push_back(&s);
        }

        header(ctx, parent, title, std::to_string(rows.size()), theme::type::H1);
        const float noteH = digestNote_.empty() ? 0.0f : kDigestNoteH;
        if (!digestNote_.empty())
            div(ctx, mk(parent, 3),
                ComponentConfig{}
                    .with_label(digestNote_)
                    .with_size(ComponentSize{pixels(std::max(40.0f, paneW - 48.0f)), pixels(kDigestNoteH)})
                    .with_margin(Margin{.left = pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("digest_sync_note"));

        if (rows.empty()) {
            empty_state(ctx, parent, view_glyph(app.view), emptyMsg, paneH - noteH);
            return;
        }

        float listH = paneH - kPageHeaderH - noteH;
        // The audit is a real row when it is on, so the list gives it the
        // height rather than overflowing the pane by it.
        if (hanabi::test_hooks::card_audit()) listH -= 16.0f;
        if (listH < 40.0f) listH = 40.0f;
        auto scroll = div(ctx, mk(parent, 2),
            preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f), pixels(listH)})
                .with_custom_background(theme::chrome::content())
                .with_padding(Padding{.top = pixels(6), .right = pixels(24),
                                      .bottom = pixels(6), .left = pixels(24)})
                .with_debug_name("digest_scroll"));
        // (scrollbar now drawn by afterhours)
        hanabi::apply_scroll_prefs(scroll.ent());
        // Each digest view keeps its own place, across a trip away and a
        // switch between them (they share this one scroll entity).
        keep_place(scroll.ent(), digestScroll_, static_cast<int>(app.view));

        int i = 0;
        Entity& wrap = centered_wrap(ctx, scroll.ent(), 9000, paneW - 48.0f);
        const float cardW = wrap_width(paneW);

        // Which of the matched cards is on screen. The list is not shortened:
        // the two spacers below are the exact height of the cards that were
        // skipped, so the content size, the scrollbar thumb, the clamp and the
        // y of any given card are the numbers they would have been with all of
        // them built. Blocked's job is to show everything blocked on you and
        // it still does -- this is docs/perf/SCROLL.md's fix for the sidebar's
        // rows, which is why it is a window and not the cap Home uses.
        const int n = static_cast<int>(rows.size());
        pitches_.clear();
        pitches_.reserve(static_cast<size_t>(n));
        {
            hanabi::prof::Scope _t("digest.pitch");
            hanabi::prof::AllocScope _a("digest.pitch.allocs");
            for (const auto* s : rows)
                pitches_.push_back(
                    digest::card_pitch(*s, false, subScratch_));
        }

        float viewH = 0.0f, offsetY = 0.0f, targetY = 0.0f;
        if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
            const auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
            viewH = sv.viewport_or_zero().y;
            offsetY = sv.scroll_offset.y;
            targetY = sv.scroll_target.y;
        }
        // Frame one has measured nothing, and "build the lot until it has" is
        // not a harmless fallback here: nothing retires a widget (gap upstream 2393fe3),
        // so one uncapped frame mints four entities per matched session and
        // the app carries all 2276 of them for the rest of the process. The
        // frame after it builds thirty and the census still reads 2276.
        //
        // listH is the height this pane just asked the scroll view to be, so
        // it is the viewport to within its own 12 px of padding -- a guess
        // that is one card out, on one frame, against a plateau that never
        // comes down. It is also why every measurement in this branch is an
        // entity count and not only a frame time: the frame time was already
        // right with the fallback in.
        if (viewH <= 0.0f) viewH = listH;
        const digest::CardWindow win = digest::card_window(
            n, [this](int k) { return pitches_[static_cast<size_t>(k)]; },
            viewH, offsetY, targetY);

        // The keyboard cursor walks EVERY row, built or not. Its order is the
        // list's order and its y is a sum over the list's heights, so arrowing
        // off the bottom of the window scrolls to a card the next frame builds
        // rather than stopping at the edge of what happens to be on screen.
        // This is why digest_card is told not to do its own bookkeeping below:
        // it would count the built cards a second time and put every skipped
        // one at the wrong y.
        for (int k = 0; k < n; ++k) {
            const float h = pitches_[static_cast<size_t>(k)];
            listRows_.push_back(rows[static_cast<size_t>(k)]->id);
            if (!app.listCursorId.empty() &&
                rows[static_cast<size_t>(k)]->id == app.listCursorId) {
                listCursorY_ = listY_;
                listCursorH_ = h;
            }
            list_extent(h);
        }

        hanabi::prof::Scope _tbuild("digest.build");
        hanabi::prof::AllocScope _abuild("digest.build.allocs");
        card_spacer(ctx, wrap, 90, win.above);
        // Keyed on the window SLOT, never the card index. mk() retains an
        // entity per distinct id forever and nothing retires one (gap upstream 2393fe3),
        // so index keys would mint four entities for every card ever scrolled
        // past -- the virtualization would be perfect and the leak would be
        // exactly the one it was written to remove. SCROLL.md section 3
        // measured that at +180 live blocks per 1000 frames on the sidebar.
        for (int k = win.first; k < win.last; ++k)
            digest_card(ctx, wrap, ++i, *rows[static_cast<size_t>(k)], app,
                        false, cardW, false, false);
        card_spacer(ctx, wrap, 91, win.below);

        cardsBuilt_ = i;
        cardsMatched_ = n;
        cardsFirst_ = win.first;
        hanabi::test_hooks::card_audit_counts() = {i, n, win.first};
        digest_audit(ctx, parent);
        scroll_cursor_into_view(scroll.ent(), listH);
    }

    // The stand-in for cards that were not built. One entity, the exact height
    // of the cards it replaces, so every measurement downstream of it is the
    // number it would have been.
    void card_spacer(UIContext<InputAction>& ctx, Entity& parent, int id,
                     float h) {
        if (h <= 0.0f) return;
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("digest_spacer"));
    }

    void home_cards(UIContext<InputAction>& ctx, Entity& wrap,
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

    // Reused across frames so the pitch pass costs no allocation once the
    // catalog has been seen at its largest. clear() keeps the capacity.
    std::vector<float> pitches_;
    int homeMatched_ = 0;
    int homeFirstBuilt_ = -1;
    std::vector<const api::SessionSummary*> digestRows_;
    model::HomeBuckets homeBuckets_{kMaxSection};
    std::string subScratch_;

    // The cards this frame BUILT, against the sessions that matched, and the
    // row the build started at. See test_hooks::card_audit.
    int cardsBuilt_ = 0;
    int cardsMatched_ = 0;
    int cardsFirst_ = 0;

    void digest_audit(UIContext<InputAction>& ctx, Entity& parent) {
        if (!hanabi::test_hooks::card_audit()) return;
        div(ctx, mk(parent, 8),
            ComponentConfig{}
                .with_label("digest cards " + std::to_string(cardsBuilt_) +
                            " of " + std::to_string(cardsMatched_) + " @ " +
                            std::to_string(cardsFirst_))
                .with_size(ComponentSize{percent(1.0f), pixels(14)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("digest_audit"));
    }

    // Collapse internal runs of whitespace to single spaces and trim ends, so
    // titles with stray double-spaces ("watchdog   mana…") read cleanly and
    // don't waste width before the ellipsis. Cheap, allocation-light.
    // Display-only strip of a single leading "[P] " / "[P]" parked marker. The
    // sidebar strips this for its row labels (the status glyph already conveys
    // parked/attention); the Home digest cards must match so "[P] Foo" shows as
    // "Foo". This is a LABEL-only transform — the underlying SessionSummary is
    // never mutated, so state derivation is unaffected. Conservative: one
    // leading marker only.
    static std::string strip_parked_marker(const std::string& in) {
        return fmtutil::display_title(in);  // shared canonical impl
    }

    static std::string normalize_title(const std::string& in) {
        // The VIEW, not the owning form: strip_parked_marker's only job is to
        // drop a leading "[P] ", and copying the whole title to do it was one
        // malloc per card per frame for a transform that removes bytes.
        const std::string_view src = fmtutil::display_title_view(in);
        std::string out;
        out.reserve(src.size());
        bool prev_space = false;
        for (char c : src) {
            const bool ws = (c == ' ' || c == '\t' || c == '\n' || c == '\r');
            if (ws) {
                if (!out.empty() && !prev_space) out.push_back(' ');
                prev_space = true;
            } else {
                out.push_back(c);
                prev_space = false;
            }
        }
        if (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }

    // Display-only secret redaction for transcript text. Conversation content
    // can contain real credentials a user pasted or a tool echoed (e.g. an
    // "export NAVI_API_KEY=…" line, a JWT, a bearer token) — hanabi should not
    // render those in the clear. This masks the obvious high-signal shapes and
    // is applied ONLY at render time (the underlying api::Message is untouched,
    // so a copy/export of the real data is unaffected — this is about not
    // shoulder-surfing a secret on screen). Conservative: only long opaque
    // tokens are masked, so normal prose is never mangled.
    static std::string redact_secrets(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        const std::string kMask = "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2"
                                  "[redacted]";  // ••• [redacted]
        auto is_tok = [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
                   c == '+' || c == '/' || c == '=';
        };
        size_t i = 0, n = in.size();
        while (i < n) {
            // A markdown image line keeps its address: it is drawn as a
            // picture or a chip whose button needs the real source, and a long
            // path or file id is not a credential's shape in that position.
            if (i == 0 || in[i - 1] == '\n') {
                const size_t e = in.find('\n', i);
                const size_t end = e == std::string::npos ? n : e;
                if (hanabi::md_image::parse_line(std::string_view(in.data() + i, end - i))) {
                    out.append(in, i, end - i);
                    i = end;
                    continue;
                }
            }
            // Scan the next run of token-ish chars.
            if (is_tok(in[i])) {
                size_t j = i;
                while (j < n && is_tok(in[j])) ++j;
                const size_t len = j - i;
                std::string_view tok(in.data() + i, len);
                // Mask a JWT (starts "eyJ" and long) or any very long opaque
                // token (>= 24 chars with no space) — the shapes real API keys
                // / bearer tokens / session ids take. Under the threshold we
                // keep the text verbatim so ordinary words are never touched.
                const bool jwt = len >= 12 && tok.substr(0, 3) == "eyJ";
                if (jwt || len >= 32) {
                    out += kMask;
                } else {
                    out.append(in, i, len);
                }
                i = j;
            } else {
                out.push_back(in[i]);
                ++i;
            }
        }
        return out;
    }

    // Strip inline-markdown DELIMITERS from a display string so the body reads
    // cleanly instead of showing literal backticks/asterisks (messages critique
    // #3 — the fastest "not a real product" tell). We can't yet COLOR the runs
    // (afterhours' styled-label spans don't word-wrap — gap upstream a1b9a4b), so the honest
    // interim is to drop the markers: `code` -> code, **bold** -> bold,
    // __bold__ -> bold. Display-only (api::Message untouched). Conservative:
    // only removes matched paired delimiters, leaves lone `*`/`_`/`` ` `` alone
    // (e.g. "a * b" or a path with underscores is untouched).
    static std::string display_source(const api::Message& m) {
        std::string t = redact_secrets(m.text);
        if (m.role == api::Role::Assistant && m.kind == api::EventKind::Text &&
            m.subtitle != "thinking")
            t = hanabi::thinking_tags::unwrap(t);
        return t;
    }
    static bool draws_no_bubble(const api::Message& m) {
        return m.role == api::Role::Assistant && m.kind == api::EventKind::Text &&
               m.subtitle != "thinking" && m.attachments.empty() &&
               !hanabi::thinking_tags::is_blank(m.text) &&
               hanabi::thinking_tags::is_blank(hanabi::thinking_tags::unwrap(m.text));
    }

    static std::string strip_inline_md(const std::string& in) {
        // Inline markers (**bold**/`code`/_italic_) are NO LONGER stripped here:
        // the rich (assistant) path renders them as colored spans (md_to_spans)
        // and the flat (user) path strips them via strip_inline_markers(). This
        // now only applies per-line normalization (bullets / rules).
        return normalize_md_lines(in);
    }
    // Remove matched inline markers (**bold**/__bold__/`code`) WITHOUT styling —
    // used for the flat (user-bubble) path, which renders a single plain label
    // and has no per-line span rendering. The rich (assistant) path keeps the
    // markers and renders them as colored spans via md_to_spans instead.
    static std::string strip_inline_markers(const std::string& in) {
        auto strip_paired = [](std::string s, const std::string& d) {
            std::string r;
            r.reserve(s.size());
            size_t i = 0;
            while (i < s.size()) {
                if (s.compare(i, d.size(), d) == 0) {
                    size_t close = s.find(d, i + d.size());
                    if (close != std::string::npos && close > i + d.size()) {
                        std::string inner = s.substr(i + d.size(),
                                                     close - (i + d.size()));
                        if (inner.find('\n') == std::string::npos) {
                            r += inner;
                            i = close + d.size();
                            continue;
                        }
                    }
                }
                r += s[i++];
            }
            return r;
        };
        std::string out = strip_paired(in, "**");
        out = strip_paired(out, "__");
        out = strip_paired(out, "`");
        return out;
    }

    // ---- Inline markdown -> colored spans (gap upstream a1b9a4b now unblocked) ----------
    // afterhours styled labels now WORD-WRAP (upstream fbb6aef/1e95cd1) and
    // vary COLOR per run (TextSpan is text+color; no per-run weight). So instead
    // of stripping `code`/**bold**/_italic_ markers, we render each as a
    // distinct COLOR: inline code in an accent tint, bold/italic in bright
    // primary. Returns the VISIBLE text (markers removed) + the color runs; the
    // visible text is what BOTH measure and render use for wrap/height, so the
    // virtualization mirror stays exact (markers never affect layout).
    using InlineParse = hanabi::md::Spans;
    static InlineParse md_to_spans(const std::string& line) {
        hanabi::prof::tick("text.md_spans");
        hanabi::prof::tick("text.md_bytes", line.size());
        const hanabi::md::Palette palette{theme::text_primary(), theme::accent(), theme::text_primary()};
        if (line.find('$') != std::string::npos)
            return hanabi::md::inline_spans(hanabi::inline_math::rewrite_line(line, prose_glyph_check()),
                                            palette);
        return hanabi::md::inline_spans(line, palette);
    }
    static const hanabi::inline_math::GlyphCheck& prose_glyph_check() {
        static std::string facesKey;
        static std::unordered_map<std::uint32_t, bool> memo;
        static const hanabi::inline_math::GlyphCheck check = [](std::uint32_t cp) {
            const auto it = memo.find(cp);
            if (it != memo.end()) return it->second;
            const std::string user = side_face(true);
            const std::string assistant = side_face(false);
            const bool ok = hanabi::fonts::face_has_glyph(user.c_str(), cp) &&
                            hanabi::fonts::face_has_glyph(assistant.c_str(), cp);
            memo.emplace(cp, ok);
            return ok;
        };
        const std::string key = side_face(true) + "|" + side_face(false);
        if (key != facesKey) {
            facesKey = key;
            memo.clear();
        }
        return check;
    }
    // Visible (marker-free) length of a line, for wrap/height math. MUST match
    // md_to_spans(line).visible.size() so measure and render agree.
    static std::string md_visible(const std::string& line) {
        return md_to_spans(line).visible;
    }
    // Line-by-line: bullet markers -> "•", ordered "1." kept, hr -> dashes.
    // The face a side's message text draws in. Empty preference, or a face
    // that is not loaded, means the app font -- so a reader who never opened
    // the setting sees exactly what they saw before it existed.
    static std::string side_face(bool user) {
        const std::string& key = user ? Settings::get().get_user_font()
                                      : Settings::get().get_assistant_font();
        if (key.empty()) return {};
        return hanabi::fonts::face_name(key,
                                        Settings::get().get_font_weight());
    }

    static std::string normalize_md_lines(const std::string& in) {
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
    // Approx char budget that fits in `widthPx` at the given font size, so a
    // title uses the card's REAL available width before ellipsizing rather
    // than a fixed 40-char cap that leaves wide cards ~60% empty (defect #4).
    // ~0.52*fontSize per glyph is a good average for this proportional font;
    // clamped to a sane floor so a narrow pane still shows a few chars.
    static size_t char_budget(float widthPx, float fontPx) {
        float per = fontPx * 0.52f;
        if (per < 5.0f) per = 5.0f;
        long n = static_cast<long>(widthPx / per);
        if (n < 6) n = 6;
        return static_cast<size_t>(n);
    }

    // The card's displayed title: whitespace-normalised, "[P] " stripped, and
    // ellipsized to the title column -- memoized on the whole argument tuple.
    //
    // Pure in (raw title, card width, title fraction): char_budget is pure in
    // (width, font px) and theme::type::TITLE is a compile-time constant, so
    // there is nothing here that can go stale behind the key. It was three
    // heap allocations per card per frame -- the strip's copy, the normalised
    // string, and the ellipsized result -- for an answer that is the same one
    // every frame until the pane is resized.
    //
    // 128 entries: 63 cards are on screen at 1180x949 and the Home view has no
    // animated width the way the sidebar's fold does, so the working set is
    // the cards themselves and the tail is short. LRU rather than clear-when-
    // full, for the reason src/util/text_cache.h gives.
    static const std::string& card_title(const std::string& raw,
                                         float cardWidthPx, float titleFrac) {
        static constexpr std::size_t kCardTitleEntries = 128;
        static hanabi::text::TextKeyCache<std::string> memo(kCardTitleEntries);
        if (const std::string* hit = memo.find(raw, cardWidthPx, titleFrac)) {
            hanabi::prof::tick("cache.cardtitle_hit");
            return *hit;
        }
        hanabi::prof::tick("cache.cardtitle_miss");
        const std::string norm = normalize_title(raw);
        std::string cut;
        if (cardWidthPx > 0.0f) {
            // Inner width = card width - 32px L/R padding, times the title's
            // flex fraction, minus slack for the ellipsis glyph.
            const float titlePx = (cardWidthPx - 32.0f) * titleFrac - 6.0f;
            cut = fmtutil::ellipsize(norm,
                                     char_budget(titlePx, theme::type::TITLE));
        } else {
            cut = fmtutil::ellipsize(norm, 40);
        }
        return memo.put(raw, cardWidthPx, titleFrac, std::move(cut));
    }

    // A digest card's sub-line and its height live in ecs/digest_layout.h.
    // They moved out of this file when the digest lists were windowed: the
    // window has to know a card's height WITHOUT building the card, so the
    // height stopped being something the card decides on the way past and
    // became arithmetic two callers share. It is also the only part of this
    // 8000-line UI header that a unit test can reach
    // (tests/unit/test_digest_layout.cpp).

    static const char* tag_label(api::ThreadTag t) {        switch (t) {
            case api::ThreadTag::Blocked: return "BLOCKED";
            case api::ThreadTag::Waiting: return "WAITING";
            case api::ThreadTag::Review: return "REVIEW";
            case api::ThreadTag::Done: return "DONE";
            case api::ThreadTag::Failed: return "FAILED";
            default: return "";
        }
    }    static theme::Color tag_fg(api::ThreadTag t) {
        switch (t) {
            case api::ThreadTag::Blocked: return theme::tag_blocked_fg();
            // The same green the row's Waiting mark uses, so the chip and the
            // mark agree about which kind of wanting this is.
            case api::ThreadTag::Waiting: return theme::tag_ready_fg();
            case api::ThreadTag::Review: return theme::tag_ready_fg();
            case api::ThreadTag::Done: return theme::tag_done_fg();
            case api::ThreadTag::Failed: return theme::destructive();
            default: return theme::text_faint();
        }
    }
    static theme::Color tag_bg(api::ThreadTag t) {
        // The tag_*_bg tokens are intentionally low-alpha "soft tints". The UI
        // rect fill can't alpha-blend (afterhours gap #13), so pre-composite the
        // tint OVER the card surface (panel_bg_2) into an opaque color — giving
        // the intended subtle pill instead of a saturated solid block.
        const theme::Color surface = theme::chrome::raised();
        switch (t) {
            case api::ThreadTag::Blocked:
                return theme::over(theme::tag_blocked_bg(), surface);
            case api::ThreadTag::Waiting:
                return theme::over(theme::tag_ready_bg(), surface);
            case api::ThreadTag::Review:
                return theme::over(theme::tag_ready_bg(), surface);
            case api::ThreadTag::Done:
                return theme::over(theme::tag_done_bg(), surface);
            case api::ThreadTag::Failed:
                return hanabi::surface::destructive_surface();
            default: return surface;
        }
    }

    // Effective chip for a card. Digest cards get a chip whenever they carry a
    // derived verdict — that's tag != None (BLOCKED/REVIEW/DONE) OR, for a
    // self-running thread that carries no tag, a green RUNNING chip so running
    // cards reach chip-parity with blocked/done ones (v3 defect #7) instead of
    // looking unfinished in a chip-bearing layout. Returns "" label when the
    // card is genuinely calm (no chip).
    static bool has_chip(const api::SessionSummary& s) {
        return s.tag != api::ThreadTag::None ||
               s.state == api::ThreadState::Running;
    }
    static const char* chip_label(const api::SessionSummary& s) {
        if (s.tag != api::ThreadTag::None) return tag_label(s.tag);
        if (s.state == api::ThreadState::Running) return "RUNNING";
        return "";
    }
    // RUNNING reuses the green ready tokens (tag_ready_fg/bg) — an existing
    // green already in theme.h, so no new token and no theme.h edit.
    static theme::Color chip_fg(const api::SessionSummary& s) {
        if (s.tag != api::ThreadTag::None) return tag_fg(s.tag);
        if (s.state == api::ThreadState::Running) return theme::tag_ready_fg();
        return theme::text_faint();
    }
    static theme::Color chip_bg(const api::SessionSummary& s) {
        if (s.tag != api::ThreadTag::None) return tag_bg(s.tag);
        if (s.state == api::ThreadState::Running)
            return theme::over(theme::tag_ready_bg(), theme::chrome::raised());
        return theme::chrome::raised();
    }

    // Renders one digest card. `emphasizeMeta` gives the subtitle/metadata a
    // bit more weight/contrast — used for the actionable "waiting on you"
    // rows so the most-actionable signal reads stronger than passive ones.
    // ---- Keyboard cursor over a digest list --------------------------------
    // The rows of the list drawn last frame, in draw order, and a running
    // content-y for the one being drawn now. Every element that takes vertical
    // space in a list adds its own extent as it renders (list_extent), so the
    // cursor's y is a sum of what actually got drawn rather than a mirror of
    // the layout kept in a second place.
    std::vector<std::string> listRows_, listRowsPrev_;
    // How many VISUAL rows the composer's draft occupied on the frame just
    // rendered, clamped to kComposerMaxRows.
    //
    // Read one frame late, and that is the point rather than a compromise:
    // text_area's own `with_auto_grow` sizes the FIELD from
    // `state.layout_cache.line_count()` at the top of its call, which is the
    // count the PREVIOUS frame's rebuild left there. Taking the same number
    // from the same place, one frame after it was written, is the only way the
    // box around the field and the field itself can be guaranteed to agree --
    // and they must, or a three-line draft either clips against a one-line box
    // or leaves a gap under a six-line one. It also costs nothing: the count
    // is already computed, so nothing here wraps the draft a second time.
    //
    // The alternative was hanabi::text::wrapped_line_count over the draft with
    // the composer's own width, memoized like the transcript's. That is a
    // second wrap of the same string against a width this side has to derive
    // from the widget's padding rules, and it can disagree by a line. This
    // cannot.
    // Last frame's wrapped row count of each pane's field, for next frame's
    // box; one per pane, because two composers with one count grew each
    // other's field.
    std::array<size_t, model::kMaxPanes> composerRows_ = [] {
        std::array<size_t, model::kMaxPanes> rows;
        rows.fill(1);
        return rows;
    }();
    double lastTextZoom_ = 1.0;
    bool liveBody_ = false;
    std::string renderSessionId_;
    const std::vector<api::Message>* renderMessages_ = nullptr;
    int lastLineSpacing_ = hanabi::line_spacing::kDefault;
    // Whether each pane's field had the caret last frame (the caret-follow
    // rule acts on the rising edge).
    std::array<bool, model::kMaxPanes> composerFocusedLast_ = {};
    std::array<model::ComposerIds, model::kMaxPanes> composerIdsLast_ = {};
    float listY_ = 0.0f;
    float listCursorY_ = -1.0f;
    float listCursorH_ = 0.0f;
    bool listScrollPending_ = false;
    static constexpr float kListTopPad = 6.0f;  // the scroll panel's own pad

    // One-shot: HANABI_FIND_STEP is a stand-in for a keypress, so it fires
    // once and not every frame.
    bool findStepApplied_ = false;
    model::CaretYield composerYield_;
    // Last frame's verdict, for the edge where the composer takes the keyboard
    // back. Starts held: the app opens with no surface up and no other field
    // carrying a caret, which is exactly what composer_holds_keyboard says.
    bool composerHeldKeyboard_ = true;
    bool modelPopoverWasOpen_ = false;
    bool contextPopoverWasOpen_ = false;
    bool planPopoverWasOpen_ = false;
    bool changesPopoverWasOpen_ = false;
    // The @ picker's rows for the last draft that asked (render_composer).
    struct MentionMemo {
        std::string draft;
        std::uint64_t revision = ~std::uint64_t{0};
        std::string exclude;
        std::string webBase;
        std::uint64_t spacesRevision = 0;
        std::vector<hanabi::mention::Row> rows;
    } mentionMemo_;
    // The thread names drawn in the reply being rendered (render_rich_body's
    // caller sets it), so its lines can make them links.
    std::vector<std::pair<std::string, std::string>> richTitleLabels_;
    // Home's and the digests' places across a trip away (ui/scroll_memory.h).
    hanabi::ui::ScrollMemory homeScroll_;
    hanabi::ui::ScrollMemory digestScroll_;
    static void keep_place(Entity& scrollEnt, hanabi::ui::ScrollMemory& memory, int key) {
        keep_scroll_place(scrollEnt, memory, key);
    }
    // The files-changed fold for the session the strip shows, kept until a
    // tool row it reads changes (changes_for).
    struct ChangesMemo {
        std::string sessionId;
        std::size_t signature = 0;
        std::vector<api::changes::File> files;
    } changesMemo_;
    struct AskRowId {
        const std::string* question;
        const std::string* option;
        afterhours::EntityID id;
    };
    std::vector<AskRowId> askRowIds_;
    afterhours::EntityID askEnterRow_ = 0;
    afterhours::EntityID askFocusedRow_ = 0;
    // A paged ask card turned its page by Next or Return: put the caret on
    // the new page's primary button once it is built.
    bool askFocusPrimary_ = false;

    void list_extent(float h) { listY_ += h; }

    // True when this frame's arrow press moved the cursor.
    bool move_list_cursor(AppComponent& app) {
        const std::vector<std::string>& rows = listRowsPrev_;
        // A cursor whose row is gone — the view switched, a filter changed, a
        // section folded — is dropped rather than carried onto a list that
        // never had it.
        const auto at = std::find(rows.begin(), rows.end(), app.listCursorId);
        if (!app.listCursorId.empty() && at == rows.end())
            app.listCursorId.clear();
        if (app.arrow != ArrowIntent::List || rows.empty()) return false;

        size_t idx = 0;
        if (app.listCursorId.empty()) {
            // The first press lands on the near end, so Down enters the list
            // from the top and Up from the bottom.
            idx = (app.arrowDelta > 0) ? 0 : rows.size() - 1;
        } else {
            const size_t cur = static_cast<size_t>(at - rows.begin());
            // Clamped, not wrapped: jumping from the last row back to the
            // first reads as a bug in a list whose end you can see.
            idx = (app.arrowDelta > 0) ? std::min(cur + 1, rows.size() - 1)
                                       : (cur == 0 ? 0 : cur - 1);
        }
        app.listCursorId = rows[idx];
        listScrollPending_ = true;
        return true;
    }

    // Bring the cursor row into the viewport. Called after the list is built,
    // so the extents it reads are this frame's.
    void scroll_cursor_into_view(Entity& scrollEnt, float listH) {
        if (!listScrollPending_) return;
        listScrollPending_ = false;
        if (listCursorY_ < 0.0f) return;
        if (!scrollEnt.has<afterhours::ui::HasScrollView>()) return;
        auto& sv = scrollEnt.get<afterhours::ui::HasScrollView>();
        const float viewH =
            (sv.viewport_or_zero().y > 1.0f) ? sv.viewport_or_zero().y : listH;
        const float top = listCursorY_;
        const float bot = listCursorY_ + listCursorH_;
        float off = sv.scroll_offset.y;
        if (top < off) off = top;
        else if (bot > off + viewH) off = bot - viewH;
        else return;
        sv.scroll_offset.y = off;
        hanabi::set_scroll_target_y(sv, off);
        sv.clamp_scroll();
    }

    void digest_card(UIContext<InputAction>& ctx, Entity& parent, int id,
                     const api::SessionSummary& s, AppComponent& app,
                     bool emphasizeMeta = false, float cardWidthPx = 0.0f,
                     bool grouped = false, bool trackCursor = true) {
        // The card is a raised surface (panel_bg_2, one step ELEVATED above the
        // pane's panel_bg) plus a hairline border so it reads as floating above
        // the pane in BOTH modes — in light the border is what sells the lift
        // (panel_bg_2 is a hair darker than the white pane, so fill alone would
        // read recessed). Consistent 14/16 padding keeps text off the edges.
        // Compute the sub-line ONCE up front so the layout can adapt to it.
        // On a real backend a card has no rich preview, so the sub-line is just
        // a bare relative age ("1h") — putting that alone on its own row wastes
        // ~half the card and makes a preview-less list look empty (Gabe: "the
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
                ComponentConfig{}
                    .with_label(std::string(subLine))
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
            div(ctx, mk(card.ent(), 2),
                ComponentConfig{}
                    .with_label(std::string(subLine))
                    .with_size(ComponentSize{percent(1.0f), pixels(16)})
                    .with_margin(Margin{.top = pixels(3), .right = pixels(0),
                                        .bottom = pixels(0), .left = pixels(0)})
                    .with_transparent_bg()
                    .with_custom_text_color(emphasizeMeta
                                                ? theme::text_primary()
                                                : theme::text_secondary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("dc_sub"));
        }
    }

    // A calm skeleton placeholder card shown while the FIRST session list is
    // still loading and no cache exists yet. It mirrors a real card's footprint
    // (same ~52px height + margins) with two dim bars (a wide "title" + a short
    // "meta"), so a cold-launch pane reads as "loading content" instead of
    // flashing a false "all caught up". No animation (afterhours has no shimmer
    // primitive — gap AN-11); the muted static bars are enough to signal pending.
    void skeleton_card(UIContext<InputAction>& ctx, Entity& parent, int idx) {
        auto card = div(ctx, mk(parent, 700 + idx),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(52)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(3), .right = pixels(0),
                                    .bottom = pixels(5), .left = pixels(0)})
                .with_padding(Padding{.top = pixels(11), .right = pixels(16),
                                      .bottom = pixels(11), .left = pixels(16)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_roundness(theme::layout::ROUNDNESS_BOX)
                .with_debug_name("skeleton_card"));
        // Title bar (~55% width). Use a clearly-visible raised tone (border
        // level, composited over the card) — the old hover_bg-over-panel wash
        // was near-invisible on the card (~#37 on #2a2a31), so the skeleton read
        // as a broken page rather than "loading" (critique #10). The bars take
        // the raised hairline, which clears 3:1 on panel_bg_2 by construction;
        // border() under the reference palette is ~1.05:1 there and the bars
        // vanished again.
        div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(0.55f), pixels(12)})
                .with_custom_background(theme::border_raised())
                .with_margin(Margin{.bottom = pixels(8)})
                .with_roundness(0.4f)
                .with_debug_name("skeleton_title"));
        // Metadata bar (~30% width, one step dimmer than the title).
        div(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(0.30f), pixels(10)})
                .with_custom_background(theme::over(
                    theme::Color{theme::border_raised().r, theme::border_raised().g,
                                 theme::border_raised().b, 160},
                    theme::panel_bg_2()))
                .with_roundness(0.4f)
                .with_debug_name("skeleton_meta"));
    }

    // ---------------- Home digest ------------------------------------------
    void render_home(UIContext<InputAction>& ctx, Entity& parent,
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
        // a FALSE "nothing to do" flashed for the whole fetch (Gabe: slow to
        // open / looks frozen). Instead, while the list is genuinely loading and
        // we have nothing to show yet, render calm skeleton placeholder rows so
        // the app reads as "loading" rather than empty. (A WARM launch paints the
        // stale disk cache instantly, so sessions is non-empty and this is
        // skipped — this only bites the first-ever launch.)
        const bool noRows = app.sessions.empty();
        if (noRows && app.listState == LoadState::Loading) {
            for (int k = 0; k < 6; ++k) skeleton_card(ctx, wrap, k);
            return;
        }
        // A list that FAILED with nothing to show is not "all caught up" --
        // that sentence was the empty state lying about an error. It says
        // what happened, in words (signed out is never a status code), and
        // offers the one move: try again (kt-qu8m).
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

        if (!anyAttention) {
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

    static std::string upper(std::string s) {
        return fmtutil::to_upper(std::move(s));
    }

    // Section header: a distinct LABEL — uppercase, letter-spaced, faint —
    // so it reads as a quiet grouping label vs the larger primary-color card
    // titles beneath it. `first` drops the leading margin so the top section
    // doesn't push a gap under the h1.
    //
    // Clicking one folds its shelf. Returns true when the shelf is folded, so
    // the caller skips its cards. The chevron is DRAWN, not typed: the font has
    // no triangles (gap #48) and a missing codepoint paints nothing at all.
    bool section_label(UIContext<InputAction>& ctx, Entity& parent,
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
                .with_label(" ")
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

    // ---------------- Sub-agent panel (transcript-only) --------------------
    //
    // The mock (mock/assets/ui.js `subItemHtml` / `renderTranscript`) renders a
    // panel at the TOP of the transcript listing each sub-agent as a row with a
    // status shape (working ring / done dot / blocked triangle), a title, and a
    // status note. Per docs/decisions.md this visualization lives ONLY here in
    // the transcript, never in the sidebar.
    //
    // IMPORTANT — data source: the current api types (api::Session / api::Message
    // in src/api/types.h) carry NO sub-agent / sub-session / child field, and the
    // MockClient seeds none. The mock HTML's `subs:[{title,state,note}]` array has
    // no representation in the C++ model. So we drive this panel from the one real
    // per-step signal that DOES exist: Tool-role messages. Each tool message is a
    // discrete agent work-step (a shell/sql/etc run), which is exactly the "a
    // sub-task ran" notion the panel visualizes. We render them as "done" steps
    // (they carry a completed result), keyed for collapse by message id. See the
    // task report for the precise api-type addition needed to fully populate the
    // mock's richer running/blocked sub-agent rows.
    enum class SubGlyph { Working, Done, Blocked };

    static theme::Color sub_glyph_color(SubGlyph g) {
        switch (g) {
            case SubGlyph::Working: return theme::accent();
            // DONE reads GREEN (v3 #12): the "done" success token, not the blue
            // tag_done_fg (which reads as "just another accent" next to the
            // running ring). tag_ready_fg is the theme's green success color.
            case SubGlyph::Done: return theme::tag_ready_fg();
            case SubGlyph::Blocked: return theme::tag_blocked_fg();
        }
        return theme::text_faint();
    }

    // Draw the sub-agent status shape centered in `rect`. Replicates the sidebar's
    // shape vocabulary locally (no dependency on sidebar_system.h): a hollow ring
    // for a running sub-agent, a filled dot for done, an up-triangle for blocked.
    static void draw_sub_glyph(RectangleType rect, SubGlyph g) {
        const theme::Color c = sub_glyph_color(g);
        const float cx = rect.x + rect.width * 0.5f;
        const float cy = rect.y + rect.height * 0.5f;
        switch (g) {
            case SubGlyph::Working:
                // Hollow ring (outline, not filled) — mirrors the mock's
                // .glyph.g-working animated pulse ring, minus the animation.
                afterhours::draw_ring(cx, cy, 3.0f, 4.6f, 24, c);
                break;
            case SubGlyph::Done: {
                // Filled GREEN dot with a small check inside — a positive,
                // finished affordance (v3 #12) that reads distinctly from the
                // hollow accent running-ring. The check is drawn in the pane
                // surface color so it "cuts" out of the dot.
                afterhours::draw_circle_v(afterhours::vec2{cx, cy}, 5.0f, c);
                const theme::Color k = theme::panel_bg_2();
                afterhours::draw_line_ex(
                    afterhours::vec2{cx - 2.4f, cy + 0.2f},
                    afterhours::vec2{cx - 0.6f, cy + 2.2f}, 1.4f, k);
                afterhours::draw_line_ex(
                    afterhours::vec2{cx - 0.6f, cy + 2.2f},
                    afterhours::vec2{cx + 2.6f, cy - 2.2f}, 1.4f, k);
                break;
            }
            case SubGlyph::Blocked:
                afterhours::draw_triangle(
                    afterhours::vec2{cx, cy - 4.5f},
                    afterhours::vec2{cx - 5.0f, cy + 4.5f},
                    afterhours::vec2{cx + 5.0f, cy + 4.5f}, c);
                break;
        }
    }

    // Map a sub-agent state to its status glyph (used by the rollup chips).
    static SubGlyph sub_glyph_for(api::SubAgentState st) {
        switch (st) {
            case api::SubAgentState::Running: return SubGlyph::Working;
            case api::SubAgentState::Done: return SubGlyph::Done;
            case api::SubAgentState::Blocked: return SubGlyph::Blocked;
            case api::SubAgentState::Failed:
                return SubGlyph::Blocked;
        }
        return SubGlyph::Working;
    }

    // Quiet, collapsible sub-agent ROLLUP (target: "N sub-agents • done" one
    // line that expands to compact chips). De-emphasized (no shouty ALL-CAPS
    // panel). Returns the total height it occupied (for virtualization math).
    // Only shown when the session carries REAL sub-agents — tool activity now
    // has its own dense rows, so we no longer duplicate it here.
    static constexpr float kSubAgentRowH = hanabi::control::kComfortableHitTarget;
    static constexpr float kSubRollupHeadChrome = 34.0f;
    static constexpr float kSubAgentMargin = 8.0f;
    static constexpr float kSubAgentChipH = 26.0f;

    // Trailing spacer under the last message, so it can be scrolled clear of
    // the pane bottom instead of sitting flush against it.
    static constexpr float kTranscriptBottomPad = 28.0f;
    // The transcript scroll view's own vertical padding. Named because the
    // layout ledger's clamp has to count it the way the scroll view does.
    static constexpr float kTranscriptScrollPadTop = 12.0f;
    static constexpr float kTranscriptScrollPadBottom = 10.0f;

    // Height of the sub-agent rollup, WITHOUT rendering it — the transcript
    // needs the number during its measure pass, before it knows where in the
    // column the rollup will actually sit.
    static float sub_agent_panel_height(AppComponent& app, const Pane& pane) {
        const auto& subs = pane.openSession->sub_agents;
        if (subs.empty()) return 0.0f;
        float total = kSubAgentMargin + kSubAgentRowH + kSubAgentMargin;
        if (app.expandedPiles.count("__subagents__") != 0) {
            const int rows = (chip_count(subs) + 2) / 3;
            total += 6.0f + rows * (kSubAgentChipH + 6.0f);
        }
        return total;
    }

    // Does this sub-agent get a chip of its own? A finished one does not,
    // unless the reader has asked for finished work: on a thread that spawned
    // a dozen helpers it is the done ones that bury the two still running.
    // Global, so the answer is the same in every thread — Settings ->
    // Behavior -> Sub-agents.
    static bool sub_agent_listed(const api::SubAgent& sa) {
        return sa.state != api::SubAgentState::Done ||
               Settings::get().get_show_finished_subagents();
    }

    // How many chips the expanded rollup draws: the listed sub-agents, plus one
    // more saying how many were left out. The measure pass and the render have
    // to agree on this or the transcript reserves the wrong height.
    static int chip_count(const std::vector<api::SubAgent>& subs) {
        int listed = 0;
        for (const auto& sa : subs)
            if (sub_agent_listed(sa)) ++listed;
        const int hidden = static_cast<int>(subs.size()) - listed;
        return listed + (hidden > 0 ? 1 : 0);
    }

    float sub_agent_panel(UIContext<InputAction>& ctx, Entity& col,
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
        const std::string key = "__subagents__";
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
                .with_label(" ")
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

    // One compact sub-agent chip: glyph + short title.
    void sub_chip(UIContext<InputAction>& ctx, Entity& parent, int id,
                  SubGlyph g, const std::string& title) {
        auto chip = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{children(), pixels(kSubAgentChipH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(3), .right = pixels(10),
                                      .bottom = pixels(3), .left = pixels(8)})
                .with_margin(Margin{.right = pixels(6), .bottom = pixels(6)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_roundness(0.5f)
                .with_debug_name("sub_chip"));
        div(ctx, mk(chip.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(12), pixels(16)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(5)})
                .with_on_draw_fg([g](RectangleType rr) {
                    draw_sub_glyph(rr, g);
                })
                .with_debug_name("sub_chip_glyph"));
        div(ctx, mk(chip.ent(), 2),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(title, 28))
                .with_size(ComponentSize{children(), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("sub_chip_title"));
    }

    // ---------------- Chat transcript --------------------------------------

    // ---- Minimap rail -----------------------------------------------------
    static model::FollowMemory& seeded_latch(model::PaneState& state) {
        if (!state.latchSeeded) {
            state.latchSeeded = true;
            state.latch.follow = Settings::get().get_jump_to_latest();
        }
        return state.latch;
    }

    // The mark a row wears on the rail: the row's kind, and for a bubble its
    // author. O(1) from the ledger's classification and the message's role.
    bool turn_starred_at(int index) const {
        if (renderMessages_ == nullptr) return false;
        const std::string_view key = hanabi::transcript_copy::turn_key_at(*renderMessages_, index);
        return !key.empty() && Settings::get().is_turn_starred(renderSessionId_, std::string(key));
    }

    hanabi::minimap::Mark row_mark(const model::RowGeom& g,
                                   const api::Message& m, int index) const {
        if (g.kind == model::RowGeom::Bubble && turn_starred_at(index))
            return hanabi::minimap::Mark::Starred;
        switch (g.kind) {
            case model::RowGeom::ToolPile:
            case model::RowGeom::ToolBlock:
                return hanabi::minimap::Mark::Machinery;
            case model::RowGeom::Spawn:
            case model::RowGeom::Delivery:
            case model::RowGeom::Event:
            case model::RowGeom::Element:
                return hanabi::minimap::Mark::Notice;
            case model::RowGeom::Bubble:
                return m.role == api::Role::User ? hanabi::minimap::Mark::Ask
                                                 : hanabi::minimap::Mark::Reply;
            default:
                return hanabi::minimap::Mark::Note;
        }
    }

    // The rail's marks, read through the height index at the rail's own
    // resolution. A rail `railH` tall can draw railH / kMinDotH marks and no
    // more, so that is the number of samples: each covers a slice of content
    // height, the rows in the slice are found by two O(log N) lookups, and
    // the slice wears the highest-priority visible mark among them. A slice
    // holding more rows than a bounded probe count is sampled at evenly
    // spaced ranks -- at 2 px per slice nothing finer could be drawn anyway.
    // A short thread (fewer rows than the rail has slots) keeps one exact
    // mark per row, which is the density the navigator test expects; that
    // walk is bounded by the rail, not the thread. Never O(N) on a width
    // step, a token or a total change: O(cap * (log N + probes)).
    std::vector<hanabi::minimap::Slot> sample_minimap_slots(
        const model::TranscriptLedger& led,
        const std::vector<api::Message>& msgs, float subH, float totalH,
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
                                                    subH + led.top_of(r),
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
            out.push_back(hanabi::minimap::Slot{static_cast<int>(r0), subH + y0,
                                                y1 - y0, best});
        }
        return out;
    }

    void minimap_rail(UIContext<InputAction>& ctx, Entity& parent,
                      Entity& scrollEnt, const model::TranscriptLedger& led,
                      const std::vector<api::Message>& msgs, float subH,
                      float paneW, float railTopY, float listH, float totalH,
                      float viewH, float scrollY, bool& follow,
                      hanabi::minimap::DragState& drag, model::PaneState& state,
                      bool itemsChanged) {
        // A gesture outlives the frame that started it; a rail does not. When
        // the rail stops being drawn under a held button — the thread shrank
        // below worth_showing, the reader switched tabs, the pane got narrow —
        // the state has to go with it, or the next press inherits a drag
        // nobody started.
        if (led.rows() == 0 || !Settings::get().get_show_minimap() ||
            !hanabi::minimap::worth_showing(totalH, viewH) ||
            !scrollEnt.has<afterhours::ui::HasScrollView>()) {
            drag = {};
            return;
        }
        const float railH = listH - 12.0f;
        if (railH < 40.0f) {
            drag = {};
            return;
        }
        const float railX = paneW - hanabi::minimap::kRailW -
                            hanabi::minimap::kRailInset;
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
            const float want = hanabi::minimap::scrub_offset(
                drag.anchorOffset, ctx.mouse.pos.y - drag.anchorY, railH, viewH,
                totalH);
            sv.scroll_offset.y = want;
            hanabi::set_scroll_target_y(sv, want);
            sv.clamp_scroll();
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
                                  state.minimapLeadH != subH;
        if (rebuildSlots) {
            std::size_t visited = 0;
            state.minimapSlots =
                std::make_shared<const std::vector<hanabi::minimap::Slot>>(
                    sample_minimap_slots(led, msgs, subH, totalH, railH,
                                         Settings::get().get_minimap_hidden_marks(),
                                         visited));
            hanabi::prof::tick("minimap.slot_rebuild");
            hanabi::prof::tick("minimap.rows_visited", visited);
            hanabi::prof::gauge("minimap.frame_probes_max", visited);
            state.minimapTotalH = totalH;
            state.minimapRailH = railH;
            state.minimapLeadH = subH;
        } else {
            hanabi::prof::tick("minimap.slot_cache_hit");
        }
        const auto slots = state.minimapSlots;
        hanabi::prof::gauge("minimap.items", led.rows());
        hanabi::prof::gauge("minimap.marks", slots->size());

        const float markSlop =
            std::max(0.0f, hanabi::control::kComfortableHitTarget -
                               hanabi::minimap::kRailW) *
            0.5f;
        auto marks = button(ctx, mk(rail.ent(), 901),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{
                    pixels(std::max(hanabi::minimap::kRailW,
                                    hanabi::control::kComfortableHitTarget)),
                    pixels(railH)})
                .with_absolute_position()
                .with_translate(-markSlop, 0.0f)
                .with_transparent_bg()
                .with_custom_hover_bg(afterhours::Color{0, 0, 0, 0})
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f)
                .with_skip_tabbing(true)
                .with_on_draw_fg([slots, totalH, hot,
                                  markSlop](RectangleType r) {
                    for (const auto& slot : *slots) {
                        const float h = hanabi::minimap::slot_h(
                            slot.height, totalH, r.height);
                        if (h <= 0.0f) continue;
                        const float y = r.y + hanabi::minimap::slot_h(
                                                  slot.topY, totalH, r.height);
                        hanabi::minimap::draw_mark(
                            RectangleType{r.x + markSlop, y,
                                          hanabi::minimap::kRailW, h},
                            slot.mark, hot);
                    }
                })
                .with_debug_name("minimap_marks"));
        if (marks && !slots->empty() && railRect.height > 0.0f) {
            const float ratio = std::clamp(
                (ctx.mouse.pos.y - railRect.y) / railRect.height, 0.0f, 1.0f);
            const float contentY = ratio * totalH;
            if (contentY >= slots->front().topY) {
                const hanabi::minimap::Slot* selected = &slots->front();
                for (const auto& slot : *slots) {
                    if (slot.topY > contentY) break;
                    selected = &slot;
                }
                const float want = std::max(0.0f, selected->topY - 12.0f);
                sv.scroll_offset.y = want;
                hanabi::set_scroll_target_y(sv, want);
                sv.clamp_scroll();
                follow = false;
            }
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

    static ecs::model::TranscriptRenderCache& render_cache() {
        static ecs::model::TranscriptRenderCache c;
        // It holds line counts, measured heights and hugged widths -- all of
        // them measurements, none of them keyed by anything that moves when
        // the reader swaps the face behind DEFAULT_FONT from Settings. One
        // check here covers both the per-message memo and the hug memo, which
        // share this store on purpose (see transcript_render_cache.h).
        static unsigned epoch = hanabi::text::font_epoch();
        if (epoch != hanabi::text::font_epoch()) {
            epoch = hanabi::text::font_epoch();
            c.clear();
        }
        return c;
    }

    // Chat welcome / empty state (no thread open): a centered hero — brand mark,
    // a greeting, and a few suggestion chips — instead of a bare "open a thread"
    // note in a tall void. Modern-chat "What can I help with?" landing.
    void render_chat_welcome(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, float paneW, float paneH) {
        const float chipW = std::max(180.0f, std::min(360.0f, paneW - 48.0f));
        float colH = paneH - 20.0f;
        if (colH < 120.0f) colH = 120.0f;
        auto col = div(ctx, mk(parent, 90),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(colH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("chat_welcome"));
        // Brand mark (the sparkle), muted.
        div(ctx, mk(col.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(40), pixels(40)})
                .with_custom_background(theme::over(theme::accent_soft(),
                                                    theme::panel_bg_2()))
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(12.0f)
                .with_on_draw_fg([](RectangleType r) {
                    hanabi::icons::draw_at("brand", r.x + r.width * 0.5f,
                                           r.y + r.height * 0.5f, 30.0f,
                                           theme::text_secondary());
                })
                .with_debug_name("welcome_mark"));
        div(ctx, mk(col.ent(), 2),
            ComponentConfig{}
                .with_label("What can I help with?")
                .with_size(ComponentSize{pixels(chipW), pixels(28)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::H1)
                .with_alignment(TextAlignment::Center)
                .with_margin(Margin{.top = pixels(14), .bottom = pixels(4)})
                .with_roundness(0.0f)
                .with_debug_name("welcome_greeting"));
        div(ctx, mk(col.ent(), 3),
            ComponentConfig{}
                .with_label("Start with a prompt or write your own below")
                .with_size(ComponentSize{pixels(chipW), pixels(22)})
                .with_margin(Margin{.bottom = pixels(12)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_debug_name("welcome_subtitle"));
        // An optional name for the thread this page will create (Knots
        // kt-2guz; the reference's "Thread name (optional)"). Empty keeps the
        // usual naming from the first line of the prompt. Styled as the
        // app's other fields, at the composer's width of the column.
        if (app.view == SmartView::Chat) {
            hanabi::ui::edged_text_input(
                ctx, mk(col.ent(), 5), app.newThreadName,
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(chipW), pixels(hanabi::surface::kFieldH)})
                    .with_margin(Margin{.bottom = pixels(14)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_border(theme::border(), pixels(1.0f))
                    .with_corner_radius(hanabi::surface::kControlCorner),
                "new_thread_name", hanabi::surface::kFieldH * hanabi::surface::kFieldFontRatio,
                "Thread name (optional)");
        }
        static const char* kChips[] = {
            "Summarize what's waiting on me",
            "What changed since I last looked?",
            "Draft a status update",
        };
        auto chips = div(ctx, mk(col.ent(), 4),
            ComponentConfig{}
                .with_size(ComponentSize{children(), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("welcome_chips"));
        for (int i = 0; i < 3; ++i) {
            auto chip = button(ctx, mk(chips.ent(), 10 + i),
                hanabi::surface::option_row(chipW, 38.0f, false, 2,
                                            theme::panel_bg_2())
                    .with_label(kChips[i])
                    .with_padding(Padding{.top = pixels(6), .left = pixels(14),
                                          .bottom = pixels(6),
                                          .right = pixels(14)})
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_margin(Margin{.bottom = pixels(8)})
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name("welcome_chip_" + std::to_string(i)));
            if (chip) {
                // Seed the LANDING composer's kickoff draft (below) instead of
                // opening the modal overlay — the composer picks up welcomeSeed
                // in kickoff mode, so the chip pre-fills the visible input and
                // the user hits Send/Enter to start the new session.
                app.welcomeSeed = kChips[i];
            }
        }
    }

    // ---- SPLIT VIEW: two transcripts side by side ---------------------------
    // Left is panes[0], right is panes[1], and both go through the SAME
    // render_transcript with their own Pane. There is no swap: what used to
    // happen here was to move panes[0]'s session out to a local, move the
    // right-hand thread in, render, and move both back -- so for the duration
    // of the right pane's build every global that said "the open thread" was
    // lying, and an early return anywhere inside would have left one pane's
    // transcript parked in the other pane's field.
    //
    // The divider is draggable. Its own hit strip is wider than the line it
    // draws (a 1px target is not a target), and the drag lives on the app
    // rather than in a local static for the reason every gesture in this app
    // does: the widget is rebuilt every frame, so the gesture cannot be.
    // The divider's WIDTH is its hit target; the line it paints is 1px.
    static constexpr float kDividerW = model::kDividerW;
    static constexpr float kMinimumPaneW = model::kMinimumPaneW;

    void render_split(UIContext<InputAction>& ctx, Entity& parent,
                      AppComponent& app, float paneW, float paneH,
                      float composerH) {
        const int panes = static_cast<int>(app.active_pane_count());
        const std::vector<float> widths = pane_widths(app, paneW);

        auto rowWrap = div(ctx, mk(parent, 4100),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(paneW), pixels(paneH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("split_row"));

        // Both panes carry a composer now, so both give up the strip's
        // height (this used to be the focused pane's alone). The ask card
        // rides only the focused pane's composer, so the other pane keeps
        // the card's share of the row for its transcript.
        const float askH = ask_card_h(app);
        for (int i = 0; i < panes; ++i) {
            if (i > 0) divider_bar(ctx, rowWrap.ent(), app, paneW, i - 1);
            const float h = paneH - composerH + (app.focusedPane == i ? 0.0f : askH);
            pane_column(ctx, rowWrap.ent(), app, i, widths[static_cast<std::size_t>(i)], h);
        }
        close_split_button(ctx, parent, app, paneW);
    }

    // Close-split affordance: a small x pinned to the top-right of the whole
    // main pane. Clicking it goes back to one pane.
    void close_split_button(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float paneW) {
        auto closeBtn = div(ctx, mk(parent, 4150),
            ComponentConfig{}
                .with_label("\xc3\x97")
                .with_size(ComponentSize{
                    pixels(hanabi::control::kComfortableHitTarget),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_absolute_position()
                .with_translate(paneW - 30.0f, 8.0f)
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(5.0f)
                .with_render_layer(4)
                .with_debug_name("split_close"));
        closeBtn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (closeBtn.ent().get<afterhours::ui::HasClickListener>().down)
            app.requestSplitClose = true;
    }

    // The left pane's width in pixels, from the persisted ratio, clamped so a
    // drag can never reduce either side to nothing.
    static constexpr float kAskUsablePaneW = model::kAskUsablePaneW;

    static bool split_fits(float usable) { return model::split_fits(usable); }

    static float clamped_split_left(float desired, float usable) {
        return model::clamped_split_left(desired, usable);
    }

    static float split_left_width(const AppComponent& app, float paneW) {
        return model::split_left_width(hanabi::clamp_split_ratio(app.splitRatio), paneW);
    }

    static std::vector<float> pane_widths(const AppComponent& app, float paneW) {
        return model::pane_widths(static_cast<int>(app.active_pane_count()),
                                  hanabi::clamp_split_ratio(app.splitRatio), app.paneShares, paneW);
    }

    // ONE pane of the split. The debug name carries the pane index, and that
    // is not cosmetic: a scroll view is reachable from outside this app only
    // by its debug name (afterhours_gaps.md #147), so with two of them on
    // screen a name that used to identify one widget now identifies two --
    // whichever the entity walk happens to reach first. Every named widget
    // inside a pane gets the same treatment (see pane_suffix).
    //
    // Pane 0 keeps the UNSUFFIXED names it has always had, so every scripted
    // assertion, every soak arm and every screenshot of the single-pane app
    // still addresses exactly what it addressed before.
    void pane_column(UIContext<InputAction>& ctx, Entity& parent,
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

    // The focused pane's marker: an accent hairline along the top of the pane.
    void focus_edge(UIContext<InputAction>& ctx, Entity& parent, float h) {
        (void)h;
        div(ctx, mk(parent, 4180),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(2.0f)})
                .with_absolute_position()
                .with_translate(0.0f, 0.0f)
                .with_custom_background(theme::accent())
                .with_roundness(0.0f)
                .with_render_layer(5)
                .with_debug_name("split_focus_edge"));
    }

    // Where a pane sits on SCREEN, for the hit tests that cannot ask the
    // widget tree (the click-to-focus above runs before the pane is built, and
    // afterhours hands out no rect until layout has run).
    static RectangleType pane_screen_rect(const AppComponent& app, int index) {
        auto* layout = find_singleton<LayoutComponent>();
        if (layout == nullptr) return RectangleType{0, 0, 0, 0};
        const auto& r = layout->main;
        // The whole column, composer row included: a click in a pane's
        // composer is a click in that pane (each pane has its own now).
        (void)index;
        const float paneH = r.height + layout->composer.height;
        if (app.active_pane_count() > 2) {
            const std::vector<float> widths = pane_widths(app, r.width);
            const std::size_t at = static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(widths.size()) - 1));
            float x = r.x;
            for (std::size_t j = 0; j < at; ++j) x += widths[j] + kDividerW;
            return RectangleType{x, r.y, widths[at], paneH};
        }
        const float leftW = split_left_width(app, r.width);
        if (index == 0) return RectangleType{r.x, r.y, leftW, paneH};
        return RectangleType{r.x + leftW + kDividerW, r.y,
                             r.width - leftW - kDividerW, paneH};
    }

    // The divider, and the drag along it.
    //
    // imm::divider is the LIBRARY's separator, not a hand-rolled one, and the
    // first version of this was hand-rolled before that was checked. What it
    // gets right and the hand-rolled one did not: the movement it reports is a
    // DELTA, so grabbing the bar 3px off centre moves it by what the mouse
    // moved rather than snapping the bar to the cursor. The hand-rolled one
    // set the ratio from the absolute mouse x and jumped on every grab.
    //
    // The 5px width is the hit target -- a 1px bar is not something a person
    // can reliably grab -- and the line the reader sees is 1px, painted down
    // the middle. Puffin has no 5px rules anywhere and the parity captures
    // would have caught it; the widget being wider than its ink is the way to
    // have both.
    void divider_bar(UIContext<InputAction>& ctx, Entity& parent,
                     AppComponent& app, float paneW, int which = 0) {
        const bool dragging = app.splitDragging;
        auto d = divider(ctx, mk(parent, which == 0 ? 2 : 4200 + which), Axis::X,
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kDividerW), percent(1.0f)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([dragging](RectangleType r) {
                    const float x = std::round(r.x + (r.width - 1.0f) * 0.5f);
                    afterhours::draw_rectangle(
                        RectangleType{x, r.y, 1.0f, r.height},
                        dragging ? theme::accent() : theme::border());
                })
                .with_debug_name(which == 0 ? std::string("split_divider")
                                            : "split_divider_" + std::to_string(which + 1)));
        // `down` on the element is the gesture; the app keeps the flag only so
        // the line can say it is being dragged. The library owns the gesture's
        // lifetime, which is what the old bool on the app was standing in for.
        const bool down =
            d.ent().template has<afterhours::ui::HasDragListener>() &&
            d.ent().template get<afterhours::ui::HasDragListener>().down;
        app.splitDragging = (which == 0 ? false : app.splitDragging) || down;
        if (!d) return;
        const int panes = static_cast<int>(app.active_pane_count());
        if (panes > 2) {
            const float usable = paneW - kDividerW * static_cast<float>(panes - 1);
            if (usable <= 1.0f) return;
            app.paneShares = model::shares_after_drag(model::normalized_shares(app.paneShares, panes),
                                                      which, d.template as<float>(), usable,
                                                      model::kPaneMinWidth);
            return;
        }
        const float usable = paneW - kDividerW;
        if (usable <= 1.0f) return;
        const float delta = d.template as<float>();
        const float nextLeft = split_left_width(app, paneW) + delta;
        app.splitRatio = clamped_split_left(nextLeft, usable) / usable;
    }

    // ---------------- "New since you last looked" --------------------------
    // A thread that gained twelve messages overnight looks exactly like one
    // that gained none: you reopen it, land at the bottom, and have no idea
    // where to start reading. Every mature client draws a line.
    //
    // The boundary is the newest message timestamp from the last time this
    // thread was open, persisted per thread. Messages after it are new.
    static constexpr float kNewDividerH = 26.0f;

    static void new_divider(UIContext<InputAction>& ctx, Entity& parent,
                            int id, int count, float rowW) {
        const std::string label =
            std::to_string(count) +
            (count == 1 ? " new message" : " new messages");
        // The label is a real text element, not something painted in
        // on_draw_fg: drawn text never reaches the visible-text registry, so a
        // divider drawn wholesale would be invisible to every assertion about
        // it. The rule is drawn, the words are a widget.
        float lw = 120.0f;
        if (auto* fm = afterhours::EntityHelper::get_singleton_cmp<
                afterhours::ui::FontManager>())
            lw = afterhours::measure_text(fm->get_active_font(), label.c_str(),
                                          theme::type::SM, 1.0f)
                     .x;
        constexpr float kGap = 10.0f;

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
        float ruleW = rowW - lw - kGap;
        if (ruleW < 8.0f) ruleW = 8.0f;
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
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
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(lw + 2.0f),
                                         pixels(kNewDividerH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::highlight())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name("new_divider_label"));
    }

    // ---------------- Date dividers ----------------------------------------
    // Every row carries how long ago it was ("3h", "2d"), which answers
    // "recently?" and never answers "which day?". A thread worked over a week
    // reads as one undifferentiated column, and the moment a night passed
    // mid-conversation is invisible.
    //
    // So a row naming the day is drawn above the first message of each new
    // local calendar day. The day boundary is the rule rather than the
    // breakdown's "more than four hours": this row says a DAY's name, and a
    // gap rule would print "Tuesday, August 18" twice on a Tuesday and print
    // nothing at all when a conversation ran past midnight.
    //
    // Nothing above the first message: a thread's opening line does not need
    // to be told it is the first thing that happened.
    static constexpr float kDateDividerH = 26.0f;

    static bool starts_new_day(const api::Message& prev,
                               const api::Message& curr) {
        if (prev.created_at <= 0 || curr.created_at <= 0) return false;
        return !fmtutil::same_local_day(prev.created_at, curr.created_at);
    }

    // The rule is DRAWN, not typed: Roboto has no Box Drawing block and a
    // codepoint the font lacks paints nothing at all (afterhours_gaps.md #48).
    // The label is a real text element for the same reason as in new_divider —
    // drawn text never reaches the visible-text registry, so a divider painted
    // wholesale would be invisible to every assertion about it.
    static void date_divider(UIContext<InputAction>& ctx, Entity& parent,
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
        float lw = 90.0f;
        if (auto* fm = afterhours::EntityHelper::get_singleton_cmp<
                afterhours::ui::FontManager>())
            lw = afterhours::measure_text(fm->get_active_font(), label.c_str(),
                                          theme::type::SM, 1.0f)
                     .x;
        constexpr float kGap = 12.0f;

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
        float ruleW = std::min(72.0f,
                               (rowW - lw - 2.0f * kGap) * 0.5f);
        if (ruleW < 8.0f) ruleW = 8.0f;
        const auto rule = [&](int childId) {
            div(ctx, mk(row.ent(), childId),
                ComponentConfig{}
                    .with_label(" ")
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
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(lw + 2.0f * kGap),
                                         pixels(kDateDividerH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("date_divider_label"));
        rule(3);
    }

    // ---------------- Run-outcome divider ----------------------------------
    // A run ending is the one thing in a transcript that is not somebody
    // speaking, and Puffin draws it as such: a hairline across the column with
    // the server's own word for how the run ended centred in it
    // (`AgentcloudTranscriptView.runSeparator`, an `HStack(spacing: 8)` of
    // rule / 9pt text / rule with 2pt of vertical padding). Without it a run
    // that DIED and a run that is merely quiet look identical — the thread
    // just stops, and the reader has to infer from the sidebar's tag that
    // nothing is coming.
    //
    // Only a failure is red. Puffin's own comment records why: painting
    // everything that was not `completed` in the danger colour made the user's
    // own deliberate stop read as an error, and so would any outcome invented
    // after this build. Anything else prints in the faint text colour, and the
    // word is the backend's own string rather than an enum, so an outcome
    // hanabi has never heard of still reads.
    static constexpr float kRunOutcomeH = 22.0f;
    // Air above the divider row, on top of the turn's own kTurnGapBot.
    //
    // Measured, not derived: with the rule centred in a 22px row the reference
    // wants it at y299 and hanabi put it at y296. Puffin's separator is a
    // stack ITEM -- `bubbleBreathing = 9` under the bubble plus
    // `itemSpacing = 6` before the next row plus its own
    // `.padding(.vertical, 2)` -- where hanabi's turn gap is one number, so
    // there is no single Puffin constant this equals. The 3 is the difference
    // between the two arithmetics on the frozen frame.
    static constexpr float kRunOutcomeGapTop = 3.0f;

    // Every rule hanabi draws inside a transcript: one hairline over the
    // pane ground. The quarter-opacity muted grey this used to carry came
    // from an older reference palette, and two greys of rule in one pane is
    // still a defect a reader sees and a metric can't.
    static theme::Color transcript_rule() {
        return theme::hairline_on(theme::panel_bg());
    }


    // Puffin's `TranscriptGrouping.drawsOutcome`: a completed run is only
    // announced when it is the last thing in the thread. Mid-thread, a
    // successful run ending is noise — the next turn is the announcement.
    static bool draws_outcome(const std::string& outcome, bool isLast) {
        if (outcome.empty()) return false;
        return outcome != "completed" || isLast;
    }
    static bool draws_outcome(const api::Message& m, bool isLast) {
        return !m.run_note.empty() || draws_outcome(m.run_outcome, isLast);
    }
    static std::string outcome_label(const api::Message& m) {
        return hanabi::run_outcome::label(m.run_outcome, m.run_note);
    }

    static bool outcome_is_failure(const std::string& outcome) {
        return outcome == "failed" || outcome == "error";
    }

    // The rule is DRAWN and the word is a real text element, for the reasons
    // date_divider gives: Roboto has no Box Drawing block (gaps #48), and text
    // painted in on_draw_fg never reaches the visible-text registry, so a
    // divider drawn wholesale is invisible to every assertion about it.
    static void run_outcome_divider(UIContext<InputAction>& ctx, Entity& parent,
                                    int id, const api::Message& m, float rowW) {
        const std::string outcome = outcome_label(m);
        const theme::Color ink = outcome_is_failure(m.run_outcome)
                                     ? theme::status_blocked()
                                     : theme::text_faint();
        float lw = 30.0f;
        if (auto* fm = afterhours::EntityHelper::get_singleton_cmp<
                afterhours::ui::FontManager>())
            lw = afterhours::measure_text(fm->get_active_font(),
                                          outcome.c_str(), theme::type::MICRO,
                                          1.0f)
                     .x;
        constexpr float kGap = 8.0f;  // Puffin's HStack(spacing: 8)

        auto row = div(ctx, mk(parent, 8800 + id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kRunOutcomeH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_margin(Margin{.top = pixels(kRunOutcomeGapTop)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("run_outcome_divider"));
        // Explicit widths, never percent(1.0): a percent child in a NoWrap row
        // resolves against the whole ROW and shoves its siblings out (gap #53).
        // The word is centred, so each rule takes half of what it leaves.
        float ruleW = (rowW - lw - 2.0f * kGap) * 0.5f;
        if (ruleW < 8.0f) ruleW = 8.0f;
        const auto rule = [&](int childId) {
            div(ctx, mk(row.ent(), childId),
                ComponentConfig{}
                    .with_label(" ")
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
            ComponentConfig{}
                .with_label(outcome)
                .with_size(ComponentSize{pixels(lw + 2.0f * kGap),
                                         pixels(kRunOutcomeH)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("run_outcome_label"));
        rule(3);
    }

    static bool caret_on_first_line(const std::string& text, size_t caret) {
        const size_t firstBreak = text.find('\n');
        return firstBreak == std::string::npos || firstBreak >= caret;
    }

    static bool caret_on_last_line(const std::string& text, size_t caret) {
        return text.find('\n', caret) == std::string::npos;
    }

    // Is any text field holding the keyboard? While one is, the reading keys
    // belong to it: Home and End move the caret, and space is a character.
    // Make one text element selectable: hit-testable, tracked for press and
    // drag, and showing an I-beam. The listener is empty — an element with no
    // click or drag listener is never eligible to be the hot element
    // (gap #38), so it exists purely to make the pointer visible here.
    // ---- Work-tracker ids -------------------------------------------------
    // The ids this deployment can actually open. Empty whenever no tracker
    // host is configured, which is what keeps an id prose instead of a link
    // that goes nowhere (src/ui/link_detect.h says why).
    // A user message's thread references drawn by their CURRENT titles (the
    // reference's kt-dg5c; ui/thread_mention.h titled): only threads this
    // client holds are named, the rest stay their URL. Cheap when the text
    // holds no reference -- one find.
    // Whether raw message text could hold a thread reference: one find on the
    // wire text, so the per-frame paths pay nothing for the common message.
    static const std::vector<std::string>& thread_ref_prefixes(const AppComponent& app) {
        // Rebuilt only when the web base changes: this runs per message per
        // frame and must not allocate. The web app's second host rides here
        // too, or the cheap check would turn away a reference the reader
        // itself accepts.
        static std::string base;
        static std::vector<std::string> prefixes;
        if (base != app.webBaseUrl) {
            base = app.webBaseUrl;
            prefixes = hanabi::mention::readable_prefixes(base);
        }
        return prefixes;
    }
    static bool may_hold_thread_ref(const std::string& raw) {
        AppComponent* app = app_singleton();
        if (app == nullptr || app->webBaseUrl.empty()) return false;
        for (const std::string& prefix : thread_ref_prefixes(*app))
            if (raw.find(prefix) != std::string::npos) return true;
        return false;
    }
    static hanabi::mention::Titled titled_refs_of(const api::Message& m) {
        if (!may_hold_thread_ref(m.text)) return {};
        return titled_refs(display_source(m));
    }

    static hanabi::mention::Titled titled_refs(const std::string& text) {
        AppComponent* app = app_singleton();
        if (app == nullptr || !may_hold_thread_ref(text)) {
            hanabi::mention::Titled t;
            t.text = text;
            return t;
        }
        return hanabi::mention::titled(text, app->webBaseUrl, [app](const std::string& id) {
            const api::SessionSummary* s = app->find_summary(id);
            return s == nullptr ? std::string() : hanabi::mention::row_title(*s);
        });
    }

    // The drawn names' spans in the final body, in order, as thread links --
    // found by searching each name after the last, since the body has been
    // through the line normaliser since it was substituted.
    static void add_title_links(const std::string& body, const hanabi::mention::Titled& t,
                                std::vector<hanabi::links::Link>& out) {
        if (t.labels.empty()) return;
        std::size_t from = 0;
        for (const auto& [label, id] : t.labels) {
            const std::size_t at = body.find(label, from);
            if (at == std::string::npos) continue;
            out.push_back(hanabi::links::Link{at, label.size(),
                                              std::string(hanabi::links::kThreadPrefix) + id});
            from = at + label.size();
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.off < b.off; });
    }

    static std::vector<hanabi::links::Link> links_in(const std::string& text) {
        AppComponent* app = app_singleton();
        if (app == nullptr) return {};
        std::vector<hanabi::links::Link> out;
        if (!app->trackerBaseUrl.empty()) out = hanabi::links::find(text);
        // Thread references (an @ mention's URL): opened in a tab here, not
        // handed to a browser, when this client holds the thread.
        if (!app->webBaseUrl.empty()) {
            const auto threads = hanabi::mention::find_threads(text, app->webBaseUrl);
            if (!threads.empty()) {
                for (const auto& f : threads)
                    out.push_back(hanabi::links::Link{
                        f.off, f.len, std::string(hanabi::links::kThreadPrefix) + f.id});
                std::sort(out.begin(), out.end(),
                          [](const auto& a, const auto& b) { return a.off < b.off; });
            }
        }
        return out;
    }

    // Where a link goes: a tracker id to the tracker, a thread reference to
    // the web app's page for it (what the message menu copies or opens).
    static std::string link_url(const AppComponent& app, const std::string& id) {
        const std::string_view tp = hanabi::links::kThreadPrefix;
        if (id.rfind(tp, 0) == 0)
            return hanabi::mention::link_for(app.webBaseUrl, id.substr(tp.size()));
        return hanabi::links::url_for(app.trackerBaseUrl, id);
    }

    // Recolour the spans covering each link so an id reads as one. The runs
    // are split, never re-measured: the VISIBLE text is untouched, so wrap and
    // height are exactly what the measure pass computed.
    static void colour_links(InlineParse& ip,
                             const std::vector<hanabi::links::Link>& links) {
        if (links.empty() || ip.spans.empty()) return;
        const theme::Color c = theme::link();
        std::vector<afterhours::ui::TextSpan> out;
        size_t at = 0;  // byte offset of this span's start within ip.visible
        for (const auto& sp : ip.spans) {
            size_t cut = 0;  // how much of this span is already emitted
            for (const auto& l : links) {
                if (l.off + l.len <= at + cut || l.off >= at + sp.text.size())
                    continue;
                const size_t b = l.off > at + cut ? l.off - at : cut;
                const size_t e = std::min(l.off + l.len - at, sp.text.size());
                if (b > cut)
                    out.push_back(afterhours::ui::TextSpan{
                        sp.text.substr(cut, b - cut), sp.color});
                out.push_back(
                    afterhours::ui::TextSpan{sp.text.substr(b, e - b), c});
                cut = e;
            }
            if (cut < sp.text.size())
                out.push_back(afterhours::ui::TextSpan{sp.text.substr(cut),
                                                       sp.color});
            at += sp.text.size();
        }
        ip.spans = std::move(out);
    }

    // A press on an id opens it. The hit test re-derives where the run landed
    // (afterhours_gaps.md #51 — there is still no way to ask), and the pointer
    // cursor over an id comes from the same answer.
    static void link_hotspot(UIContext<InputAction>& ctx, Entity& el,
                             const std::string& text,
                             const std::vector<hanabi::links::Link>& links,
                             float fontPx,
                             const hanabi::find_highlight::Leading& lead = {}) {
        if (links.empty() || !el.has<afterhours::ui::UIComponent>()) return;
        const RectangleType r = el.get<afterhours::ui::UIComponent>().rect();
        const std::string id = hanabi::links::hit(r, text, links, fontPx,
                                                  ctx.mouse.pos.x,
                                                  ctx.mouse.pos.y, lead);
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
        // A task opens in the Companion (companion_system.h), read in-app; a
        // diff does only when Settings > General "Open diffs in Hanabi" is on
        // -- the browser first, by the owner's ruling (the reference's
        // NativeDiffPreference, default OFF). Cmd-click (Ctrl in scripts)
        // always goes to the browser.
        if ((id[0] == 'T' || (id[0] == 'D' && Settings::get().get_native_diffs())) && app->client &&
            app->client->supports_graphql() && !hanabi::keys::cmd_or_ctrl_down()) {
            app->companion.open_entity(id[0], id.substr(1));
            return;
        }
        if (id.rfind(hanabi::links::kProjectPrefix, 0) == 0 && app->client && app->client->supports_graphql() &&
            !hanabi::keys::cmd_or_ctrl_down()) {
            app->companion.open_entity('P', id.substr(hanabi::links::kProjectPrefix.size()));
            return;
        }
        if (id.rfind(tp, 0) == 0) {
            // A thread this client holds opens in a tab, as a sidebar click
            // would; one it does not hold goes to the web app's page.
            const std::string sid = id.substr(tp.size());
            if (app->find_summary(sid) != nullptr) {
                app->requestOpenTab = sid;
                return;
            }
            // A SHORTCODE (`<web app>/ACS1042`) is not an id: ask the intern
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

    static void selectable_text(UIContext<InputAction>& ctx, Entity& el,
                                const std::string& text, float fontPx,
                                const hanabi::find_highlight::Leading& lead = {}) {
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
        const auto& cmp = el.get<afterhours::ui::UIComponent>();
        const RectangleType r = cmp.rect();
        hanabi::text_select::update(el.id, r, text, fontPx, ctx.mouse.pos.x,
                                    ctx.mouse.pos.y, ctx.mouse.left_down,
                                    ctx.mouse.just_pressed, lead);
        // Test/screenshot only: adopt a pre-selected run the first time the
        // element that contains it renders. No-op unless HANABI_SELECT_DEMO is
        // set (see apply_test_knobs).
        AppComponent* sapp = app_singleton();
        if (sapp && !sapp->selectDemo.empty()) {
            const size_t at = text.find(sapp->selectDemo);
            if (at != std::string::npos) {
                auto& st = hanabi::text_select::state();
                st.owner = el.id;
                st.text = text;
                st.fontPx = fontPx;
                st.anchor = at;
                st.cursor = at + sapp->selectDemo.size();
                st.dragging = false;
                sapp->selectDemo.clear();
            }
        }
    }

    // ---- What find can actually paint --------------------------------------
    //
    // The count and the highlight must agree. The highlight is drawn per
    // RENDERED line — the string the renderer hands to draw_text_in_rect after
    // markdown normalization and inline-marker parsing — while the obvious
    // thing to count is the message's stored text. Those are different
    // strings: "**ledger**" stores ten characters and paints six, so a naive
    // scan finds matches that can never be highlighted, and the tally says 3
    // where the reader can see 2. A count that disagrees with the highlighting
    // is worse than a lower count, so counting is done over exactly the
    // strings that get painted, and nothing else is counted.
    //
    // Deliberately NOT included, because none of them are highlighted:
    // markdown tables and fenced code blocks (their own render paths), tool
    // rows, and the sub-agent chips. A match inside a code block is real and
    // this will not find it — that is a gap in the feature, not a lie about
    // it, and it is noted in the PR.
    static std::vector<std::string> paintable_lines(const api::Message& m,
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

    // Times on transcript rows are a preference: a reader who knows when the
    // conversation happened is only being crowded by four more stamps. Read
    // per use rather than cached — the toggle takes effect on the next frame,
    // with the settings sheet still open over the transcript.
    static bool show_times() { return Settings::get().get_show_timestamps(); }

    // The other three transcript preferences, read the same way and for the
    // same reason: each is answered per use so the sheet open over the
    // transcript shows the change on the very next frame.
    static bool show_date_dividers() {
        return Settings::get().get_show_date_dividers();
    }
    static bool show_reasoning() {
        return Settings::get().get_show_reasoning();
    }
    static bool fold_long_messages() {
        return Settings::get().get_fold_long_messages();
    }

    // One match: which message, and where in it.
    //
    // WHAT THE TALLY IS. Every paintable match in the loaded thread — not the
    // ones currently on screen. Bands are painted only for the messages the
    // virtualization window built, so `bands <= findCount`, and equality holds
    // only when the whole thread fits the window. That gap is the feature:
    // "3 of 47" answers "how many are in this thread", which is what it
    // answers in every other editor, and the chevrons are how you walk to the
    // 44 that are not in front of you.
    //
    // The rule that IS load-bearing runs the other way — nothing is counted
    // that find could not paint. Same rows (user and assistant, no tool rows,
    // no system captions, no thinking blocks), same normalization
    // (paintable_lines), same operator predicate on both sides, and the same
    // LOGICAL line on both sides: find_highlight::paint_bands matches over the
    // whole line and then places the hit on the wrapped ones, so a multi-word
    // query broken across a soft wrap is painted rather than counted-only
    // (docs/SEARCH.md S12). A match that survives all of that is one a scroll
    // can bring under a band.
    //
    // The remaining exception is a match in the folded tail of a long message,
    // which is at least reachable by a click on the fold rather than by
    // nothing at all.
    using Match = hanabi::find_memo::Match;

    static const std::vector<Match>& collect_matches(
        Pane& pane, const api::Session& s, const find_ops::Query& q,
        float wrapWidth, std::uint64_t foldRevision) {
        const auto before = pane.findMemo.stats();
        hanabi::find_memo::PaintPolicy policy;
        policy.wrap_width = wrapWidth;
        policy.fold_long_messages = fold_long_messages();
        policy.show_reasoning = show_reasoning();
        policy.fold_revision = foldRevision;
        const auto& out = pane.findMemo.collect(
            s, pane.transcriptVersion, q, policy,
            [](const api::Message& m, bool rich) {
                return paintable_lines(m, rich);
            });
        const auto after = pane.findMemo.stats();
        hanabi::prof::tick("find.memo_hit",
                           after.result_hits - before.result_hits);
        hanabi::prof::tick("find.memo_miss",
                           after.result_misses - before.result_misses);
        hanabi::prof::tick("find.rows_visited",
                           after.rows_visited - before.rows_visited);
        hanabi::prof::tick("find.message_work",
                           after.message_work - before.message_work);
        hanabi::prof::tick("find.normalize",
                           after.normalized - before.normalized);
        hanabi::prof::tick("find.normalize_reused",
                           after.normalized_reused - before.normalized_reused);
        hanabi::prof::gauge("find.memo_entries", pane.findMemo.entries());
        return out;
    }

    static const find_ops::Query& live_query() {
        static const find_ops::Query empty;
        const Pane* p = painting_pane();
        return p == nullptr ? empty : p->findMemo.query();
    }

    // What find should paint inside message `index` — the query's text, or
    // nothing at all when an operator has excluded that row.
    static std::string paint_query_for(int index) {
        const Pane* p = painting_pane();
        if (p == nullptr || !p->findOpen || p->findQuery.empty() ||
            !p->openSession)
            return std::string();
        const find_ops::Query& q = live_query();
        if (q.invalid || q.text.empty()) return std::string();
        if (!p->findMemo.row_is_paintable(static_cast<std::size_t>(index)))
            return std::string();
        return q.text;
    }

    static const std::vector<std::size_t>* paint_offsets_for(
        int messageIndex, std::size_t lineIndex) {
        const Pane* p = painting_pane();
        if (p == nullptr || messageIndex < 0) return nullptr;
        return p->findMemo.line_hits(static_cast<std::size_t>(messageIndex),
                                     lineIndex);
    }

    // Move the current match one step and ask the transcript to scroll it into
    // view. The Cmd+G chord and the find bar's chevrons both come through
    // here, so they cannot drift onto different matches.
    static void apply_find_step(Pane& pane, hanabi::find_nav::Step s) {
        if (s == hanabi::find_nav::Step::None || pane.findCount <= 0) return;
        pane.findIndex =
            hanabi::find_nav::advance(pane.findIndex, pane.findCount, s);
        pane.findCurrent = {};
        pane.findScrollPending = true;
    }

    // The find bar: an overlay pinned to the transcript's top-right, so it
    // never displaces the conversation under it.
    void find_bar(UIContext<InputAction>& ctx, Entity& parent,
                  AppComponent& app, Pane& pane, float paneW, int matchCount,
                  const find_ops::Query& q, float topOffset = 0.0f) {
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
            hanabi::surface::field(kInputW, 9, 28.0f), "find_input",
            28.0f * hanabi::surface::kFieldFontRatio);
        if (pane.findFocusPending) {
            pane.findFocusPending = false;
            ctx.set_focus(focusable_field(findField.ent()), afterhours::ui::FocusSource::Grab);
        }

        // "3 of 12", or "no matches" once something has been typed.
        std::string tally;
        if (!pane.findQuery.empty())
            tally = matchCount == 0
                        ? std::string("no matches")
                        : (std::to_string(pane.findIndex + 1) + " of " +
                           std::to_string(matchCount));
        div(ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_label(tally)
                .with_size(ComponentSize{pixels(kTallyW), pixels(16)})
                .with_margin(Margin{.left = pixels(6)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(9)
                .with_debug_name("find_tally"));

        const bool navigable = matchCount > 0;
        auto step = [&](int id, bool up) {
            auto b = button(ctx, mk(bar.ent(), id),
                ComponentConfig{}
                    .with_label(" ")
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
                .with_label(" ")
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
        // The same slot carries the other thing the bar cannot say in 74px:
        // that the thread is WINDOWED. Opening a thread fetches its newest 40
        // messages (LoaderSystem::kMessagesWindow) and older ones arrive on
        // demand, so "no matches" over a 480-message thread meant "not in the
        // 40 we have" and read as "not in this conversation" (docs/SEARCH.md
        // S9). The tally is honest about the thread it can see; this says how
        // much of the thread that is. The hint wins the slot when both apply —
        // a malformed operator makes the count meaningless, so it is the more
        // urgent of the two.
        const std::string_view note =
            find_ops::bar_note(q, !app.pane().findQuery.empty(), app.pane().hasMoreOlder);
        if (!note.empty())
            div(ctx, mk(parent, 7501),
                ComponentConfig{}
                    .with_label(std::string(note))
                    .with_size(ComponentSize{pixels(kBarW), pixels(16)})
                    .with_absolute_position()
                    .with_translate(bx, 52.0f + kBarH + 4.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(9)
                    .with_debug_name("find_hint"));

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
                    .with_translate(bx, 52.0f + kBarH + 22.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(9)
                    .with_debug_name("find_audit"));
    }

    static theme::PaneScope pane_theme_scope(const std::string& sessionId) {
        const hanabi::session_theme::Resolved r = hanabi::session_theme::resolve(
            hanabi::session_theme::parse(Settings::get().get_session_theme(sessionId)),
            theme::mode() == theme::Mode::Light, theme::accent_choice());
        return theme::PaneScope(r.light ? theme::Mode::Light : theme::Mode::Dark, r.accent);
    }

    void render_transcript(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app, Pane& pane, float paneW,
                           float paneH) {
        const theme::PaneScope paneTheme = pane_theme_scope(pane.selectedId);
        const PaneBuildScope building(pane);
        const hanabi::text_zoom::PointScaleScope zoomScope(
            theme::type::point_scale(), text_zoom(), theme::type::set_point_scale);
        // No transcript header. Puffin's pane begins at the first message: the
        // tab strip is the only thing above the transcript, and the thread's
        // identity lives in the tab caption. hanabi used to derive a display
        // title here and draw it over a muted age; both are gone for visual
        // parity (the commit message says what that costs a reader).

        if (model::is_reserved_tab(pane.selectedId) && !model::is_settings_tab(pane.selectedId)) {
            panel_placeholder(ctx, parent, app, pane.selectedId);
            return;
        }
        if (pane.transcriptState == LoadState::Error) {
            note(ctx, parent, pane.transcriptError, paneW, pane);
            return;
        }
        if (!pane.openSession) {
            // Still fetching: the welcome hero here reads as "nothing here"
            // rather than "not yet". selectedId covers the frames before the
            // loader flips transcriptState; Error already returned above.
            const bool opening = !pane.selectedId.empty() ||
                                 pane.transcriptState == LoadState::Loading ||
                                 !pane.transcriptLoadingId.empty();
            if (opening) {
                loading_spinner(ctx, parent, "Loading conversation\xe2\x80\xa6");
                return;
            }
            render_chat_welcome(ctx, parent, app, paneW, paneH);
            return;
        }
        // Per-thread switch spinner: if we're loading a thread whose content is
        // NOT what's currently in openSession (a fresh switch, no stale paint
        // to reuse), show a spinner instead of blank/wrong content. When stale
        // data for the SAME id is present, keep showing it (stale-while-
        // revalidate) rather than flashing a spinner. (Data layer guarantees
        // the fetch/parse is off the UI thread — no beachball.)
        if (pane.transcriptState == LoadState::Loading &&
            !pane.transcriptLoadingId.empty() &&
            pane.openSession->summary.id != pane.transcriptLoadingId) {
            loading_spinner(ctx, parent, "Loading conversation\xe2\x80\xa6");
            return;
        }
        renderSessionId_ = pane.openSession->summary.id;
        renderMessages_ = &pane.openSession->messages;

        float refusalH = 0.0f;
        if (const std::string* why = app.attach_refusal_reason(pane.selectedId))
            refusalH = refusal_banner(ctx, parent, *why, paneW);

        // The composer is rendered ONCE at the pane level; paneH here is
        // already the CONTENT height (pane minus composer), so the transcript
        // fills it directly — no local composer reservation.
        const bool canReply =
            app.client &&
            (app.client->supports_send() || app.client->supports_stream());
        // No header above the scroll list any more (Puffin's pane starts at the
        // first message), so the list gets the whole pane height. Kept as a
        // named zero because three call sites below position overlays relative
        // to the top of the scroll list, and they should keep reading "below
        // whatever the header is" rather than hard-coding 0.
        constexpr float kHeaderH = 0.0f;
        const float listTop = kHeaderH + refusalH;
        float listH = paneH - listTop;
        if (listH < 20.0f) listH = 20.0f;

        // Modern-chat centering: the transcript reads best in a ~720px column
        // centered in the pane. afterhours won't center a fixed child inside a
        // content-collapsing scroll, so we center via the scroll's OWN L/R
        // padding: gutter = (paneW - 720)/2, clamped to a sane minimum. On a
        // narrow pane the gutter floors and the column just uses the width.
        // 736 and symmetric: measured off the reference, where the transcript
        // content spans x=362..1097 in a 900px pane (82px of gutter a side).
        // 32 narrower than the composer's column: the transcript's own inset
        // inside the shared reading column (was a fixed 736 against 768).
        const float kReadCol = read_column(paneW) - 32.0f;
        float gutter = (paneW - kReadCol) * 0.5f;
        if (gutter < kContentInset) gutter = kContentInset;
        const float findClearance = pane.findOpen ? 33.0f : 0.0f;

        auto scrollCfg = preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f), pixels(listH)})
                .with_custom_background(theme::panel_bg());
        if (background_pane::preset() != hanabi::background::Preset::Off)
            scrollCfg.with_transparent_bg();
        auto scroll = div(ctx, mk(parent, 2),
            scrollCfg
                // Symmetric gutters center the reading column; a small extra
                // 6px is trimmed on the right for the overlay scrollbar strip.
                // The top inset is Puffin's: its transcript ScrollView pads
                // its content `EdgeInsets(top: 12, leading: 16, bottom: 12,
                // trailing: 16)`, and hanabi's 8 left the first turn sitting
                // 4px high against `ref/02_thread.png` — a constant offset
                // applied to every row in the pane, and worth 1.45 structural
                // points across the turns band on its own.
                .with_padding(Padding{.top = pixels(kTranscriptScrollPadTop + findClearance),
                                      .right = pixels(gutter),
                                      .bottom = pixels(kTranscriptScrollPadBottom),
                                      .left = pixels(gutter)})
                .with_debug_name(scroll_name(pane_index(app, pane))));
        // TEMPORARY scroll indicator (afterhours gap upstream a1b9a4b): afterhours has no
        // built-in scrollbar, so paint a thin overlay bar from the panel's live
        // HasScrollView metrics. The 14px right padding above already keeps the
        // reading column clear of the bar's right strip.
        // (scrollbar now drawn by afterhours)
        hanabi::apply_scroll_prefs(scroll.ent());

        static const bool emptyTranscriptDemo = [] {
            const char* v = std::getenv("HANABI_EMPTY_TRANSCRIPT_DEMO");
            return v != nullptr && *v != '\0' && std::string_view(v) != "0";
        }();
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
                    .with_font_size(theme::type::LG)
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
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(0.0f)
                    .with_debug_name("transcript_empty_body"));
            return;
        }

        // Fill the available pane width (Gabe's ask) rather than capping the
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
        float colW = paneW - 2.0f * gutter;
        if (colW < 120.0f) colW = 120.0f;
        Entity& col = centered_wrap(ctx, scroll.ent(), 7777, colW, colW);

        probe_drawn_turns();
        hanabi::text_select::begin_frame();
        render_cache().reset_for_thread(
            model::pane_key(pane_index(app, pane), pane.openSession->summary.id));

        // Measured here, RENDERED further down: the rollup is the first thing
        // in the column, but a short thread gets a leading spacer in front of
        // it, and the spacer's size isn't known until every item is measured.
        const float subH = sub_agent_panel_height(app, pane);
        // Where row 0 sits in the scroll view's content: under the view's own
        // top padding (which afterhours d90db15 counts into the content and
        // the scroll range, a738f48) and the rollup panel. Every conversion
        // between the ledger's y and the view's scroll offset goes through
        // this one number.
        const float ledgerOriginY = kTranscriptScrollPadTop + findClearance + subH;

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
            model::pane_states().touch(model::pane_key(pane_index(app, pane), openId0));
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
        lf.stretch_epoch = app.stretchEpoch;
        lf.unread_first = firstUnread;
        lf.find_open = pane.findOpen;
        lf.find_query = pane.findQuery;
        lf.streaming = streamingHere;
        lf.live_index = liveIdx;
        lf.stream_phase = static_cast<int>(app.streamPhase);
        lf.font_epoch = hanabi::text::font_epoch();
        lf.titles_epoch = app.threadTitlesEpoch;

        const std::string paneKey =
            model::pane_key(pane_index(app, pane), pane.openSession->summary.id);
        model::TranscriptLedger& led = model::transcript_ledgers().slot(paneKey);
        led.counters().reset();

        // The reader's place, read off LAST frame's scroll against LAST
        // frame's geometry, before anything below moves a row: the row under
        // the viewport's top edge and the offset into it, held by message id.
        float scrollYIn = 0.0f;
        float viewH = listH;
        if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
            const auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
            scrollYIn = sv.scroll_offset.y;
            if (sv.viewport_or_zero().y > 1.0f) viewH = sv.viewport_or_zero().y;
        }
        const auto id_of = [&](std::size_t i) -> std::string {
            const api::Message& m = msgs[i];
            if (!m.id.empty()) return m.id;
            if (!m.local_id.empty()) return "local:" + m.local_id;
            return "i" + std::to_string(i);
        };
        // Ledger space starts under the sub-agent rollup: a scroll inside the
        // rollup is a negative offset into row 0, never clamped away.
        model::Anchor anchor = led.rows() == 0
                                   ? model::Anchor{}
                                   : led.anchor_at(scrollYIn - ledgerOriginY, id_of);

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
                c.before += kStretchHeadH;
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
            if (is_one_line_event(m)) { c.kind = model::RowGeom::Event; return c; }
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
                c.after = kRunOutcomeH + kRunOutcomeGapTop;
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
                case model::RowGeom::Stretch: r.h = kToolRowGap + kToolRowH + kToolRowGap; break;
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
                case model::RowGeom::Event: r.h = event_row_height(); break;
                case model::RowGeom::RunOutcome:
                    r.h = kRunOutcomeH + kRunOutcomeGapTop;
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
        // A prepend the loader armed an anchor for: the ledger's anchor holds
        // the reader's row by id through the shift, so there is nothing to
        // add to the offset; the flag is consumed so the load-older trigger
        // re-arms.
        const std::string openId = pane.openSession->summary.id;
        if (pane.anchorPending == openId) pane.anchorPending.clear();

        float scrollY = scrollYIn;
        float totalH = subH + led.total();
        if (compactingHere) totalH += compaction_row_height();
        bool s_scrollOverride = false;  // a jump or key replaced the anchor
        // (b) TRIGGER + PREFETCH: when the user is near the TOP and there are
        //     older messages, request a load. A generous threshold (2 viewports)
        //     PREFETCHES before the user hits the very top, so older content is
        //     usually already there by the time they reach it — and reaching
        //     the top faster (fast scroll-up) just triggers sooner. Guarded by
        //     loadingOlder (loader clears it) so it fires once per page.
        if (pane.hasMoreOlder && !pane.loadingOlder && !pane.requestLoadOlder &&
            !hanabi::test_hooks::no_older_prefetch() &&
            pane.anchorPending.empty() && scrollY <= viewH * 2.0f) {
            pane.requestLoadOlder = true;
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
        //     does NOT set it, so that tab keeps its scroll position).
        //   * While a thread is streaming here, or the user is already AT the
        //     bottom, keep them pinned as new messages arrive.
        //   * If the user scrolled UP, leave their position alone.
        // scrollBottomPending is cleared only once we've actually pinned
        // against REAL laid-out content (content_size known) — the first render
        // frame after an open has no content_size yet, so clearing on frame 0
        // would clamp 1e9 against a stale height and never reach the true
        // bottom (the old s_bottomedId bug).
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
        // Keyed PER SESSION (not a single static) so split-view can render two
        // transcripts in one frame without their follow/scroll state clobbering
        // each other. Each pane's curId indexes its own latch.
        model::PaneState& mem =
            model::pane_states().touch(model::pane_key(pane_index(app, pane), curId));
        model::FollowMemory& latch = seeded_latch(mem);
        // A reference, because the minimap rail below is handed the latch and
        // breaks it when a drag scrubs backwards.
        bool& s_follow = latch.follow;
        float curOffset = 0.0f;
        float contentH = totalH;
        bool contentLaidOut = false;
        bool nearEnd = true;
        if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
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
                    anchor = led.anchor_at(want - ledgerOriginY, id_of);
                    s_scrollOverride = true;
                }
                // Scrolling up by hand means "stop following the bottom", the
                // same as a wheel scroll does; End means "follow again".
                s_follow = jumpEnd;
            }
        }

        // Pin to bottom on a first-open, while streaming here, or whenever the
        // follow-latch is engaged (user hasn't scrolled up).
        const bool atBottom = s_follow || nearEnd;
        // Find owns the scroll while it is open with a query: the bottom-pin
        // would drag the view back off the match the moment it landed.
        const bool findDriving = pane.findOpen && !findQ.text.empty();
        const bool pinBottom =
            !findDriving && (wantOpenBottom || streamingHere || s_follow);
        if (pinBottom && n > 0) {
            // Following: a BOTTOM anchor on the last row, resolved after the
            // row is measured this frame, so a token that grows it keeps its
            // bottom on the viewport's bottom edge.
            anchor.id = id_of(static_cast<std::size_t>(n - 1));
            anchor.row = static_cast<std::size_t>(n - 1);
            anchor.offset = led.slack_below();  // the pad (and a row in flight) stay on screen
            anchor.bottom = true;
        }

        // ---- Materialize: exact rows for the viewport, budgeted overscan --
        // Every row that intersects the viewport is measured before it is
        // built; the overscan (half a viewport each side) is measured until
        // the budget runs out; beyond the window a row's estimate positions
        // it and nothing else. Nothing estimated is ever built or hit.
        model::LedgerWindow win;
        {
            hanabi::prof::Scope _p("transcript.materialize");
            constexpr std::size_t kOverscanBudget = 64;
            if (n > 0)
                win = led.materialize(anchor, viewH, viewH * 0.5f,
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
        totalH = subH + ledgerH;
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
            const float correction = derived - sv.scroll_offset.y;
            if (pinBottom) {
                sv.scroll_offset.y = 1e9f;
                hanabi::set_scroll_target_y(sv, 1e9f);
                sv.unbuilt_content_size.y = 0.0f;
            } else if (s_scrollOverride) {
                sv.scroll_offset.y = derived;
                hanabi::set_scroll_target_y(sv, derived);
            } else if (correction != 0.0f) {
                sv.scroll_offset.y = derived;
                sv.scroll_target.y += correction;
            }
            scrollY = pinBottom ? ledgerOriginY + led.pinned_bottom_top(viewH) : derived;
        }
        if (hanabi::mprobe::on())
            for (std::size_t r = win.first; r < win.last; ++r)
                if (!led.geom(r).hidden && led.geom(r).kind == model::RowGeom::Bubble)
                    hanabi::mprobe::expect("turn#" + std::to_string(r),
                                           led.geom(r).total() - led.geom(r).before -
                                               led.geom(r).after);
        // Paragraph windowing inside a bubble reads these: where the viewport
        // is, with a margin, in content coordinates.
        const float visTop = scrollY - viewH * 0.5f;
        const float visBot = scrollY + viewH * 1.5f;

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
        // composer, chat-log style. Puffin does not: its two-message thread
        // starts directly under the tab strip with the dead space BELOW. The
        // spacer is gone so a short thread top-anchors the way the reference
        // does. (Long threads are unaffected — they never had one.)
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
            float y = subH + led.top_of(win.first);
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
                             (app.client && app.client->supports_inbox_state()) ? 1 : 0,
                             app.requestReadWrite.c_str());
            if (sum != nullptr && sum->last_seq > 0 && readSeq >= sum->last_seq && last < readSeq &&
                app.requestReadWrite.empty() && app.client && app.client->supports_inbox_state()) {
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
            sv.clamp_scroll();
            // Both fields, so the next frame does not read our own pin back as
            // a gesture — on either of the two signals the latch watches.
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
            minimap_rail(ctx, parent, scroll.ent(), led, msgs, subH, paneW,
                         listTop, listH, totalH, viewH, scrollY, s_follow,
                         mem.minimapDrag, mem,
                         led.counters().rows_measured != 0 ||
                             led.counters().rows_classified != 0);
        }

        // Floating "jump to bottom" affordance: a small down-chevron pinned to
        // the bottom-right of the transcript pane, shown only when the user is
        // scrolled UP (not at the bottom) and there's meaningfully more below.
        // Clicking snaps to the newest message. (Rendered on the parent pane,
        // absolutely positioned, above the scroll content.)
        if (!pinBottom && !atBottom && contentH > viewH + 40.0f) {
            jump_to_bottom_button(ctx, parent, scroll.ent(), app, pane, paneW,
                                  46.0f + listH);
        }

        // Top "loading older" pill: a small centered spinner + caption pinned
        // to the TOP of the transcript pane while a load-older fetch is in
        // flight, so the load has visible feedback instead of a silent
        // freeze/snap. Overlay (absolute on the parent pane) so it doesn't
        // shift the scroll content / fight the anchor math. kHeaderH offsets it
        // below the title header.
        if (pane.loadingOlder) {
            loading_older_pill(ctx, parent, paneW, listTop + 6.0f);
        }
        if (pane.findOpen)
            find_bar(ctx, parent, app, pane, paneW, pane.findCount, findQ,
                     refusalH);
        hanabi::text_select::end_frame(ctx.mouse.just_pressed);
        // (Composer is rendered once at the pane level — not here.)
        (void)canReply;
    }

    // Persistent composer pinned to the bottom of the transcript pane. A real,
    // functional afterhours text_input + a Send affordance.
    //
    // WIRING (Phase SEND): the api::Client interface now exposes
    // send_message(session_id, prompt) + supports_send(). When the backend
    // supports replies (the mock DOES; a chat-path-configured http backend
    // does), the Send button is ENABLED whenever the draft is non-empty: on
    // click it sets app.requestSendPrompt (serviced by LoaderSystem, which runs
    // send_message async and appends the user prompt + assistant reply to
    // app.pane().openSession->messages) and clears the local draft. When the backend
    // can't reply (an unconfigured http backend), the button stays disabled-
    // styled with an honest caption instead of faking it.
    // The model picker: a popover over the composer strip listing the models
    // this deployment serves (src/ui/model_menu.h says where the list comes
    // from), with the current one marked. Choosing writes the default-model
    // preference and nothing else — there is no in-flight state to show a
    // spinner for, because there is no per-session model verb in this client
    // to wait on. The settings sheet's Model row reads and writes the same
    // value, so the two can never disagree.
    static void publish_popover_occluder(Entity& popEnt) {
        if (!popEnt.has<afterhours::ui::UIComponent>()) return;
        const auto r = popEnt.get<afterhours::ui::UIComponent>().rect();
        if (r.width <= 0.0f || r.height <= 0.0f) return;
        hanabi::overlay::publish_occluder(
            hanabi::surface::Rect{r.x, r.y, r.width, r.height});
    }

    // The reference's one model panel (ModelPopover), drawn to the first
    // native capture of it (/tmp/hz-ref5/strip/model.png, 2x; the source
    // constants agree: ModelPopover.inset = 12, VStack spacing 10,
    // EffortMeter 4x8 cells gap 2): a 259pt panel; "Model" header (body,
    // semibold) with a `default` capsule and an info glyph at the right;
    // hairline; the model rows on a 20pt pitch -- 8pt radio at x 12.5, label
    // at x 30, accent + primary when current, muted otherwise -- and a
    // `default` row that names the resolved model right-aligned; hairline;
    // "Effort" (micro, semibold, muted) with the five-cell meter at the
    // right, the level rows, and `default` naming the resolved level;
    // hairline; "Harness" with a `Locked` capsule, the session's harness as
    // a checked row, and the two-line note. BOTH the resolved model's row and
    // the `default` row are lit when the session has no pin: the capture
    // shows it and it is the meaning (what runs, and that it runs by
    // default). Every row changes THIS SESSION's tuning through
    // `patch_session_options` (spec 115) -- never a Settings default -- and
    // "current" is read off the session's FOLDED tuning, so the radio moves
    // when the server's echo lands, not when the row is pressed. The harness
    // is read off the attach (`hello.state.harness`); there is no pick list,
    // the reference has none either: a harness cannot change after the first
    // message. Dismissal is the reference's InWindowPanel rule: a click
    // anywhere outside the panel and its chip closes it -- a click into the
    // other split pane included -- and so does Escape; a dismissal never
    // writes anything.
    //
    // UNVERIFIED against the capture until hanabi's own is taken beside it:
    // the exact glyph shapes (info circle, lock, checkmark), the capsule
    // stroke, and nano (8pt) text, which hanabi draws at MICRO (9pt) for
    // want of a token.
    void render_model_popover(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app, Entity& anchorEnt,
                              const Pane& ownPane) {
        if (!app.modelPopoverOpen && !modelPopoverWasOpen_) return;
        auto popRoot = mk(parent, 3200);
        RectangleType anchor =
            anchorEnt.get<afterhours::ui::UIComponent>().rect();
        anchor.y -= 24.0f;
        if (!app.modelPopoverOpen) {
            afterhours::ui::imm::popover(
                ctx, popRoot, anchor, app.modelPopoverOpen,
                afterhours::ui::overlay::Placement::Above);
            modelPopoverWasOpen_ = false;
            return;
        }
        // The panel's OPEN EDGE, whichever way it opened (the chip, /model,
        // /effort, the capture overlay, a keyboard opener): ask the
        // deployment for its menu when the snapshot is missing or old --
        // off the frame loop, at most once per open, not inside the failure
        // backoff -- and only for a conversation that exists: the kickoff
        // composer has no session to serve, so it asks nothing.
        if (!modelPopoverWasOpen_ && ownPane.openSession &&
            app.modelMenu.request_if_stale(app.client, std::chrono::steady_clock::now())) {
            std::shared_ptr<api::Client> c = app.client;
            app.modelMenu.launched(
                c, std::async(std::launch::async, [c] { return c->model_menu(); }));
        }
        modelPopoverWasOpen_ = true;

        const api::Session* session = ownPane.openSession ? &*ownPane.openSession : nullptr;
        const std::string sessionId = session ? session->summary.id : std::string();
        const api::Session::ServingModel* tuning = session ? &session->model : nullptr;
        const bool backendCan = app.client && app.client->supports_session_options();
        const bool inFlight = app.tuningInFlight.has_value() &&
                              app.tuningInFlight->sessionId == sessionId;
        const bool outcomeHere = app.tuningOutcomeSessionId == sessionId &&
                                 app.tuningOutcome != AppComponent::TuningOutcome::None;
        const bool unconfirmed =
            outcomeHere && app.tuningOutcome == AppComponent::TuningOutcome::Unconfirmed;
        const bool refused =
            outcomeHere && app.tuningOutcome == AppComponent::TuningOutcome::Refused;
        const bool canChange = session != nullptr && backendCan && !inFlight && !unconfirmed;
        std::string restriction;
        if (session == nullptr)
            restriction = "Start the conversation to change its model.";
        else if (!backendCan)
            restriction = "This backend does not support changing a session's options.";
        else if (unconfirmed)
            restriction = "Last change unconfirmed; reopen the thread to see what the server holds.";

        // The rows are what the DEPLOYMENT serves (the `models` command's
        // harness row for this session's harness): key, friendly name, the
        // default marker, and each model's own effort menu. Until the server
        // has answered -- or when it cannot -- the catalog hanabi knows is
        // shown WITH a line saying the server was not asked / did not answer,
        // never as an authoritative list.
        struct ModelRow {
            std::string id;
            std::string name;
            bool serverDefault = false;
        };
        std::vector<ModelRow> modelRows;
        std::vector<std::string> effortTokens;
        std::string effortDefaultFromMenu;
        std::string menuNote;
        const bool menuCan = app.client && app.client->supports_model_menu();
        // The row for THIS session's harness only: a menu that carries no row
        // for it -- or a session whose harness the attach did not name --
        // gets no row, never another harness's models.
        const api::ModelMenuHarness* menuRow =
            tuning ? app.modelMenu.row_for(tuning->harness) : nullptr;
        if (menuRow != nullptr) {
            for (const auto& m : menuRow->models) {
                modelRows.push_back({m.key, m.name, m.is_default});
            }
            if (!app.modelMenu.error.empty()) menuNote = "Menu refresh failed; showing the last one.";
        } else {
            for (const auto& m : hanabi::models::all())
                if (m.id != "default") modelRows.push_back({std::string(m.id),
                                                            std::string(m.name), false});
            if (!menuCan)
                menuNote = "This backend serves no model menu; showing the catalog.";
            else if (app.modelMenu.loaded && tuning && tuning->harness.empty())
                menuNote = "The server named no harness for this conversation; showing the catalog.";
            else if (app.modelMenu.loaded)
                menuNote = "The server's menu has no row for this harness; showing the catalog.";
            else if (!app.modelMenu.error.empty())
                menuNote = "The server did not answer for its menu; showing the catalog.";
            else if (app.modelMenu.inFlight.valid() &&
                     model::ModelMenuCache::same(app.modelMenu.inFlightFor,
                                                 std::weak_ptr<const api::Client>(app.client)))
                menuNote = "Asking the server for its menu\xe2\x80\xa6";
            else if (app.modelMenu.deferred_for_capacity())
                menuNote = "Waiting for room to ask the server for its menu; showing the catalog.";
            else
                menuNote = "The server has not been asked for its menu yet; showing the catalog.";
        }
        // Effort rows: the CURRENT model's own menu when the server gave one
        // (the reference's `models.first{key}.efforts`), else the flat ladder.
        {
            const std::string currentKey = tuning ? tuning->requested : std::string();
            if (menuRow != nullptr)
                for (const auto& m : menuRow->models)
                    if (m.key == currentKey && !m.efforts.empty()) {
                        effortTokens = m.efforts;
                        effortDefaultFromMenu = m.effort_default;
                    }
            if (effortTokens.empty())
                for (const auto& l : hanabi::effort::all()) effortTokens.emplace_back(l.id);
        }

        // Measured from the capture, in pt from the panel's top edge: header
        // text centre 18.5; hairlines at 36, 131, 283; model rows centred
        // 54/74/94/114 and effort rows 166..266 (pitch 20); "Effort" centre
        // 147.5; "Harness" 301.5; the Native row 321; the note's two lines
        // 339 and 349.5; panel 365 tall for 3 models. The stack below lands
        // every one of those.
        constexpr float kPopW = 259.0f;
        constexpr float kInset = 12.0f;     // left/right
        constexpr float kPadTop = 8.0f;
        constexpr float kPadBottom = 10.0f;
        constexpr float kRowH = 20.0f;
        constexpr float kHeadH = 21.0f;     // "Model" line, capsule + info at right
        constexpr float kSectionH = 17.0f;  // "Effort" line (meter at right)
        constexpr float kHarnessH = 21.0f;  // "Harness" line (Locked at right)
        constexpr float kHarnessRowH = 18.0f;
        constexpr float kRuleH = 15.0f;     // hairline slot; the line at +7
        constexpr float kLineH = 16.0f;     // restriction / footnote line
        constexpr float kNoteGap = 3.0f;    // above the harness note
        constexpr float kNoteLineH = 11.0f; // nano line pitch 10.5, rounded up
        constexpr float kGlyphX = 12.5f;
        constexpr float kGlyphW = 8.0f;
        constexpr float kLabelX = 30.0f;
        const float innerW = kPopW - kInset * 2.0f;
        const bool hasFootnote = inFlight || refused || unconfirmed;
        // Three states, as the reference has them: a known kind by its
        // display name; a kind this build has no name for, shown as the wire
        // token itself (never guessed at); an attach that did not carry one
        // -- "Not yet known" (ModelPopover.swift :483). No default to Native.
        const std::string harnessName =
            tuning && !tuning->harness.empty()
                ? hanabi::harness::display_name(tuning->harness)
                : std::string("Not yet known");
        const bool harnessKnown = tuning && !tuning->harness.empty();
        const std::vector<std::string> noteLines = {
            "The harness owns this session's runtime, so it can't change",
            "after the first message. Choose it when you start a session.",
        };
        const float popH =
            kPadTop + kHeadH + (restriction.empty() ? 0.0f : kLineH) +
            (menuNote.empty() ? 0.0f : kLineH) + kRuleH +
            kRowH * static_cast<float>(modelRows.size() + 1) + kRuleH +
            kSectionH + kRowH * static_cast<float>(effortTokens.size() + 1) +
            (hasFootnote ? kLineH : 0.0f) + kRuleH + kHarnessH + kHarnessRowH +
            kNoteGap + kNoteLineH * static_cast<float>(noteLines.size()) + kPadBottom;

        // The panel's ground is the reference's `paneColors.header`
        // (headerBg, #171F2A; the capture reads #191f29) -- hanabi's
        // chrome::sidebar(), not the raised panel_bg_2 the other popovers use.
        const theme::Color ground = theme::chrome::sidebar();
        // The reference's `paneColors.hairline` on that ground reads #434952
        // in the capture -- brighter than hanabi's border token (#262F38,
        // the rail's hairline). Derived, not a new token: mutedText at 35 %
        // over the ground lands on #404A55 (the capture's #434952 within
        // the 1x read); theme.h is not this change's to extend.
        theme::Color hairInk = theme::text_secondary();
        hairInk.a = static_cast<unsigned char>(255 * 0.35f);
        const theme::Color hairline = theme::over(hairInk, ground);
        const auto previousSurface = ctx.theme.surface;
        ctx.theme.surface = ground;
        // imm::popover builds its panel with inherit_from(config), which
        // carries colours and fonts but NOT padding: the panel keeps
        // surface::menu's 4pt. The measured insets (8 top, 12 sides, 10
        // bottom) live on an inner column instead.
        auto pop = afterhours::ui::imm::popover(
            ctx, popRoot, anchor, app.modelPopoverOpen,
            afterhours::ui::overlay::Placement::Above,
            hanabi::surface::menu(kPopW, popH, 7)
                .with_custom_background(ground)
                .with_padding(Padding{})
                .with_debug_name("model_popover"));
        ctx.theme.surface = previousSurface;
        if (!pop) return;
        publish_popover_occluder(pop.ent());
        auto column = div(ctx, mk(pop.ent(), 899),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(kPadTop), .right = pixels(kInset),
                                      .bottom = pixels(kPadBottom), .left = pixels(kInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_debug_name("model_popover_column"));
        Entity& col = column.ent();

        int key = 900;
        const auto text_line = [&](const std::string& text, theme::Color color, float h,
                                   float fontSize, const char* name, bool emphasis = false) {
            auto cfg = ComponentConfig{}
                           .with_label(text)
                           .with_size(ComponentSize{pixels(innerW), pixels(h)})
                           .with_transparent_bg()
                           .with_custom_text_color(color)
                           .with_font_size(fontSize)
                           .with_alignment(TextAlignment::Left)
                           .with_debug_name(name);
            if (emphasis) cfg.with_font_weight(theme::type::EMPHASIS);
            return div(ctx, mk(col, key++), cfg);
        };
        const auto rule = [&](const char* name) {
            div(ctx, mk(col, key++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(innerW), pixels(kRuleH)})
                    .with_transparent_bg()
                    .with_render_layer(8)
                    .with_on_draw_fg([hairline](RectangleType r) {
                        // The line sits at +7 of the 15pt slot (measured 36 of
                        // a slot that starts at 29), not centred.
                        afterhours::draw_rectangle(
                            RectangleType{r.x, std::round(r.y + 7.0f), r.width, 1.0f},
                            hairline);
                    })
                    .with_debug_name(name));
        };
        // A small stroked capsule with a word in it, drawn at the right edge of
        // the line it belongs to (the header's `default`, the harness's
        // `Locked`); optional glyph painted before the word.
        const auto capsule_at_right = [&](Entity& line, const std::string& word,
                                          bool lockGlyph, const char* name) {
            const float textW = std::ceil(theme::text_px(word.c_str(), theme::type::NANO));
            const float glyphRoom = lockGlyph ? 14.0f : 0.0f;
            const float w = textW + 12.0f + glyphRoom;
            auto cap = div(ctx, mk(line, 1),
                ComponentConfig{}
                    .with_label(word)
                    .with_size(ComponentSize{pixels(w), pixels(16.0f)})
                    .with_absolute_position()
                    .with_translate(innerW - w - (lockGlyph ? 0.0f : 18.0f), 4.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::NANO)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(9)
                    .with_on_draw_fg([lockGlyph, hairline](RectangleType r) {
                        afterhours::draw_rectangle_rounded_lines(
                            RectangleType{r.x, r.y, r.width, r.height}, 0.5f, 8,
                            hairline, std::bitset<4>().set());
                        if (lockGlyph) {
                            // A lock: body + shackle, 6x7 at the left inset.
                            const float x = r.x + 5.0f, y = r.y + 4.0f;
                            afterhours::draw_rectangle(RectangleType{x, y + 3.0f, 6.0f, 4.0f},
                                                       theme::text_secondary());
                            afterhours::draw_ring(x + 3.0f, y + 2.5f, 1.5f, 2.5f, 32,
                                                  theme::text_secondary());
                        }
                    })
                    .with_debug_name(name));
            // A label ignores padding (gap #75): the word is moved by its
            // inset so the lock has its room.
            if (cap.ent().has<afterhours::ui::HasLabel>()) {
                cap.ent().get<afterhours::ui::HasLabel>().set_text_inset(
                    Vector2Type{6.0f + glyphRoom, 0.0f});
                cap.ent().get<afterhours::ui::HasLabel>().text_x_offset = 1.0f + glyphRoom;
            }
        };

        // ── Header: "Model" · [default] (i) ──
        {
            auto head = text_line("Model", theme::text_primary(), kHeadH, theme::type::SM,
                                  "model_popover_title", /*emphasis=*/true);
            const bool modelPinned = tuning && tuning->model_pinned;
            if (tuning && !modelPinned)
                capsule_at_right(head.ent(), "default", false, "model_popover_default_capsule");
            // The info glyph: a ring with a dot, at the far right of the line.
            div(ctx, mk(head.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(14.0f), pixels(14.0f)})
                    .with_absolute_position()
                    .with_translate(innerW - 14.0f, 5.0f)
                    .with_transparent_bg()
                    .with_on_draw_fg([](RectangleType r) {
                        const float cx = r.x + r.width * 0.5f, cy = r.y + r.height * 0.5f;
                        if (hanabi::icons::draw_at("info", cx, cy, 12.0f, theme::text_faint()))
                            return;
                        afterhours::draw_ring(cx, cy, 5.0f, 6.0f, 20, theme::text_faint());
                        afterhours::draw_rectangle(RectangleType{cx - 0.5f, cy - 0.5f, 1.0f, 3.5f},
                                                   theme::text_faint());
                        afterhours::draw_rectangle(RectangleType{cx - 0.5f, cy - 3.0f, 1.0f, 1.0f},
                                                   theme::text_faint());
                    })
                    .with_debug_name("model_popover_info"));
            hanabi::a11y::set_name(head.ent(), "Model", hanabi::a11y::Role::Menu);
        }
        if (!restriction.empty())
            text_line(restriction, theme::text_faint(), kLineH, theme::type::NANO,
                      "model_popover_restriction");
        if (!menuNote.empty())
            text_line(menuNote, theme::text_faint(), kLineH, theme::type::NANO,
                      "model_popover_menu_note");
        rule("model_popover_rule_a");

        // One choice row: radio, label, optional right-aligned detail; the
        // press captures the session id NOW so a pane switch between press
        // and echo cannot redirect the change. Rows that cannot act are drawn
        // muted and their press does nothing.
        int rowKey = 0;
        const auto choice = [&](const std::string& label, bool current,
                                const std::string& detail, const std::string& name,
                                api::SessionOptionsPatch patch) {
            const bool disabled = !canChange && !current;
            // No fill band: the reference's row is radio + ink only, and a
            // hover is the plain row hover. Lit = primary ink + accent radio.
            auto row = button(
                ctx, mk(col, rowKey++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(innerW), pixels(kRowH)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_justify_content(JustifyContent::FlexEnd)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_roundness(0.0f)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_render_layer(8)
                    .with_label(label)
                    .with_font_size(theme::type::SM)
                    // Measured at 2x on the reference: the LIT row's stems
                    // are 3px against 2px on a muted row -- the semibold face
                    // (`PuffinTheme.Font.bodyEmphasis`); ours was regular.
                    .with_font_weight(current ? theme::type::EMPHASIS
                                              : afterhours::colors::FontWeight::Regular)
                    .with_alignment(TextAlignment::Left)
                    .with_custom_text_color(current ? theme::text_primary()
                                                    : (disabled ? theme::text_faint()
                                                                : theme::text_secondary()))
                    .with_on_draw_fg([current, canChange](RectangleType r) {
                        // A true circle, 8pt: a 1pt ring and a 2pt dot when
                        // lit. 64 segments -- 24 at 4pt radius reads as a
                        // rounded square at 2x (the first pair showed it);
                        // sub-pixel centre kept (DrawCircle truncates to int).
                        const float cx = r.x + kGlyphX + kGlyphW * 0.5f;
                        const float cy = r.y + r.height * 0.5f;
                        const theme::Color c =
                            current ? theme::accent()
                                    : (canChange ? theme::text_secondary()
                                                 : theme::text_faint());
                        afterhours::draw_ring(cx, cy, 3.0f, 4.0f, 64, c);
                        if (current) afterhours::draw_circle_v(Vector2Type{cx, cy}, 2.0f, c);
                    })
                    .with_debug_name(name));
            row.ent().get<afterhours::ui::HasLabel>().set_text_inset(
                Vector2Type{kLabelX, 0.0f});
            row.ent().get<afterhours::ui::HasLabel>().text_x_offset = kLabelX - 5.0f;
            // The keyboard reaches a row: it is a focusable button in the
            // panel's subtree (focus inside the panel keeps it open), Tab walks
            // it, Enter presses it; a row that cannot act loses its listener
            // below and with it its place in the walk.
            row.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
            if (!detail.empty()) {
                // The resolved value, right-aligned on the SAME line: the row
                // is a right-justified flex row, so this one child sits at the
                // inset. Nano, muted (the capture's "Opus 5" / "high").
                const float w = std::ceil(theme::text_px(detail.c_str(), theme::type::NANO)) + 2.0f;
                // The pair read the value ~3pt low against the row's label:
                // the nano text is centred in a 20pt box while the reference
                // aligns it to the body's baseline. A 14pt box, top-aligned
                // in the row, lifts it onto the same line.
                div(ctx, mk(row.ent(), 1),
                    ComponentConfig{}
                        .with_label(detail)
                        .with_size(ComponentSize{pixels(w), pixels(kRowH - 6.0f)})
                        .with_margin(Margin{.bottom = pixels(6.0f)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::NANO)
                        .with_alignment(TextAlignment::Right)
                        .with_debug_name(name + "_detail"));
            }
            const std::string spoken = label + (detail.empty() ? "" : ", " + detail) +
                                       (current ? ", selected" : "") +
                                       (disabled ? ", unavailable" : "");
            hanabi::a11y::describe(row.ent(), {.value = spoken,
                                               .role = hanabi::a11y::Role::Button,
                                               .enabled = !disabled,
                                               .selected = current});
            // A row that cannot act has NO listener: a press on it is a press
            // on the panel (nothing happens, the panel stays), not a click
            // that goes nowhere. The current row keeps its listener -- the
            // keyboard walks it -- and its press is a no-op by design (asking
            // the server for the state it already holds is the reference's
            // no-op too).
            if (disabled) {
                row.ent().removeComponentIfExists<afterhours::ui::HasClickListener>();
                return;
            }
            const int paneAt = pane_index(app, ownPane);
            hanabi::ui::act_on_press(
                row, [&app, current, sessionId, paneAt, patch] {
                    if (current || sessionId.empty()) return;
                    app.requestSessionOptions =
                        AppComponent::SessionOptionsAsk{sessionId, paneAt, patch};
                    app.modelPopoverOpen = false;
                });
        };

        // ── Model ──
        const bool modelPinned = tuning && tuning->model_pinned;
        // The pin, or the harness default the attach named, or the menu's
        // `default` marker when the attach named none (ModelMenuCache::
        // resolved_model -- the rule lives with the cache, tested there).
        const std::string resolvedModel =
            tuning ? app.modelMenu.resolved_model(tuning->harness, tuning->requested)
                   : std::string();
        for (const auto& m : modelRows) {
            // Lit when this is what RUNS: the pin, or -- with no pin -- the
            // default it resolves to (the capture lights both that row and
            // `default`).
            const bool current = tuning && resolvedModel == m.id;
            choice(m.name, current, "", "model_row_" + m.id,
                   api::SessionOptionsPatch::set_model(m.id));
        }
        choice("default", tuning && !modelPinned,
               resolvedModel.empty() ? "" : hanabi::models::display_name(resolvedModel),
               "model_row_default", api::SessionOptionsPatch::unset_model());
        rule("model_popover_rule_b");

        // ── Effort ──
        const std::string effortPin = tuning ? tuning->requested_effort : std::string();
        const std::string effortResolved =
            !effortPin.empty()              ? effortPin
            : !effortDefaultFromMenu.empty() ? effortDefaultFromMenu
                                             : std::string(hanabi::effort::default_id());
        int filled = 0;
        for (std::size_t i = 0; i < effortTokens.size(); ++i)
            if (effortTokens[i] == effortResolved) filled = static_cast<int>(i) + 1;
        {
            const int total = static_cast<int>(effortTokens.size());
            auto head = text_line("Effort", theme::text_secondary(), kSectionH,
                                  theme::type::MICRO, "effort_section", /*emphasis=*/true);
            div(ctx, mk(head.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(static_cast<float>(total) * 6.0f - 2.0f),
                                             pixels(8.0f)})
                    .with_absolute_position()
                    .with_translate(innerW - (static_cast<float>(total) * 6.0f - 2.0f), 7.0f)
                    .with_transparent_bg()
                    .with_on_draw_fg([filled, total](RectangleType r) {
                        // The meter: `total` 4x8 cells, gap 2, the first
                        // `filled` in accent, the rest muted at 30%.
                        theme::Color dim = theme::text_secondary();
                        dim.a = static_cast<unsigned char>(dim.a * 0.3f);
                        for (int i = 0; i < total; ++i)
                            afterhours::draw_rectangle_rounded(
                                RectangleType{r.x + static_cast<float>(i) * 6.0f, r.y, 4.0f, 8.0f},
                                0.25f, 4, i < filled ? theme::accent() : dim);
                    })
                    .with_debug_name("effort_meter"));
        }
        for (const auto& tokenId : effortTokens) {
            // Lit only when PINNED to this level: with no pin, the capture
            // lights `default` alone and names the resolved level beside it.
            // The label is the wire token itself ("low" ... "max"), as the
            // reference prints it.
            const bool current = effortPin == tokenId;
            choice(tokenId, current, "", "effort_row_" + tokenId,
                   api::SessionOptionsPatch::set_effort(tokenId));
        }
        choice("default", tuning && effortPin.empty(),
               tuning ? effortResolved : std::string(),
               "effort_row_default", api::SessionOptionsPatch::unset_effort());

        // ── Footnote ──
        if (inFlight)
            text_line("Waiting for the server to confirm.", theme::text_faint(), kLineH,
                      theme::type::NANO, "model_popover_footnote");
        else if (refused)
            text_line("Refused: " + app.tuningOutcomeText, theme::status_review(), kLineH,
                      theme::type::NANO, "model_popover_footnote");
        else if (unconfirmed)
            text_line("Sent, but not confirmed: " + app.tuningOutcomeText,
                      theme::status_review(), kLineH, theme::type::NANO,
                      "model_popover_footnote");
        rule("model_popover_rule_c");

        // ── Harness: read-only, the session's own; no pick list ──
        {
            auto head = text_line("Harness", theme::text_secondary(), kHarnessH,
                                  theme::type::MICRO, "harness_section", /*emphasis=*/true);
            capsule_at_right(head.ent(), "Locked", true, "harness_locked_capsule");
            auto row = div(ctx, mk(col, key++),
                ComponentConfig{}
                    .with_label(harnessName)
                    .with_size(ComponentSize{pixels(innerW), pixels(kHarnessRowH)})
                    .with_transparent_bg()
                    .with_custom_text_color(harnessKnown ? theme::text_primary()
                                                         : theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_font_weight(harnessKnown ? theme::type::EMPHASIS
                                                   : afterhours::colors::FontWeight::Regular)
                    .with_alignment(TextAlignment::Left)
                    .with_on_draw_fg([harnessKnown](RectangleType r) {
                        if (!harnessKnown) return;  // nothing to tick
                        // A checkmark where the radio sits on the rows above.
                        const float x = r.x + kGlyphX - 3.0f, cy = r.y + r.height * 0.5f;
                        afterhours::draw_line_ex(afterhours::vec2{x, cy},
                                                 afterhours::vec2{x + 2.5f, cy + 2.5f}, 1.5f,
                                                 theme::text_primary());
                        afterhours::draw_line_ex(afterhours::vec2{x + 2.5f, cy + 2.5f},
                                                 afterhours::vec2{x + 7.0f, cy - 3.0f}, 1.5f,
                                                 theme::text_primary());
                    })
                    .with_debug_name("harness_row"));
            row.ent().get<afterhours::ui::HasLabel>().set_text_inset(Vector2Type{kLabelX, 0.0f});
            row.ent().get<afterhours::ui::HasLabel>().text_x_offset = kLabelX - 5.0f;
            hanabi::a11y::set_name(row.ent(), "Harness: " + harnessName +
                                                  (harnessKnown ? ", locked" : ""));
            div(ctx, mk(col, key++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(innerW), pixels(kNoteGap)})
                    .with_transparent_bg()
                    .with_debug_name("harness_note_gap"));
            for (std::size_t i = 0; i < noteLines.size(); ++i)
                text_line(noteLines[i], theme::text_faint(), kNoteLineH, theme::type::NANO,
                          i == 0 ? "harness_note" : "harness_note_2");
        }
    }

    static model::PaneState& staged_state(const api::OutgoingTarget& target) {
        return model::pane_states().touch(
            model::pane_key(target.pane_index, target.draft_key));
    }

    static model::PaneState& staged_state(AppComponent& app) {
        return staged_state(app.current_composer_target());
    }

    static api::OutgoingMessage snapshot_composer_message(
        AppComponent& app, std::string text,
        api::OutgoingTarget target = {}) {
        if (!target.valid()) target = app.current_composer_target();
        auto& state = staged_state(target);
        return model::snapshot_outgoing(
            state, std::move(text), std::move(target),
            app.client && app.client->supports_attachments());
    }

    static void consume_composer_snapshot(const api::OutgoingMessage& message) {
        if (!message.target.valid()) return;
        auto& state = staged_state(message.target);
        for (const auto& sent : message.attachments) {
            const auto found = std::find(state.attachments.begin(),
                                         state.attachments.end(), sent);
            if (found != state.attachments.end()) state.attachments.erase(found);
        }
        state.replyDraft.clear();
        if (!message.attachments.empty()) state.attachmentNotice.clear();
        state.persistedReplyDraft.clear();
        state.persistedAttachments = state.attachments;
        api::disk_cache::save_draft_state(
            model::persisted_reply_key(message.target.pane_index,
                                       message.target.draft_key),
            api::disk_cache::Draft{"", state.attachments});
    }

    static void remember_composer_snapshot(
        const api::OutgoingMessage& message) {
        if (!message.target.valid()) return;
        auto& state = staged_state(message.target);
        state.sent.push_back(message.text);
        state.walkIndex = 0;
        state.stashedDraft.clear();
    }

    static std::vector<api::Attachment>& staged_attachments(AppComponent& app) {
        return staged_state(app).attachments;
    }

    static constexpr float kAttachChipH = 38.0f;
    static constexpr float kAttachNoteH = 16.0f;
    static constexpr float kAttachMinSlotW = 140.0f;
    static float attachment_content_w(const AppComponent& app) {
        float gutter = (app.lastComposerPaneW - read_column(app.lastComposerPaneW)) * 0.5f +
                       kComposerColInset;
        if (gutter < kContentInset) gutter = kContentInset;
        return std::max(80.0f, app.lastComposerPaneW - 2.0f * gutter);
    }
    static std::size_t attachment_columns(const AppComponent& app,
                                          std::size_t count) {
        if (count == 0) return 1;
        const auto fit = static_cast<std::size_t>(
            std::max(1.0f, std::floor(attachment_content_w(app) /
                                      kAttachMinSlotW)));
        return std::min(count, fit);
    }
    // The strip's height for the FOCUSED pane's composer; the two-target form
    // below is what a split's shared row uses (the taller of the two).
    static float attachments_h(AppComponent& app) {
        return attachments_h(app, app.current_composer_target());
    }
    static float attachments_h(AppComponent& app, const api::OutgoingTarget& target) {
        auto& state = staged_state(target);
        const std::size_t count = state.attachments.size();
        if (count == 0) {
            if (state.attachmentLayoutGrace > 0) {
                --state.attachmentLayoutGrace;
                return state.attachmentLayoutHeight;
            }
            state.attachmentLayoutHeight = 0.0f;
            return 0.0f;
        }
        const std::size_t columns = attachment_columns(app, count);
        const std::size_t rows = (count + columns - 1) / columns;
        state.attachmentLayoutHeight =
            kAttachChipH * static_cast<float>(rows) + kAttachNoteH + 6.0f +
            (rows > 1 ? 8.0f : 0.0f);
        state.attachmentLayoutGrace = 2;
        return state.attachmentLayoutHeight;
    }

    static std::size_t open_ask_index(const AppComponent& app) {
        const auto* asks = app.asks_for(app.pane().openSession->summary.id);
        if (asks == nullptr || asks->empty()) return 0;
        std::vector<hanabi::ask::AskShown> rows;
        rows.reserve(asks->size());
        for (const auto& a : *asks) {
            hanabi::ask::AskShown row;
            row.chosen = a.id() == app.askState.shownId;
            const auto at = app.askState.answers.find(a.id());
            row.has_draft = at != app.askState.answers.end() &&
                            hanabi::ask::has_draft(a, at->second);
            rows.push_back(row);
        }
        return hanabi::ask::shown_index(rows);
    }

    // The whole ask on screen: what a Submit, a Decline or a Cancel sends,
    // and what "is anything still unanswered" reads.
    static const api::PendingAsk* open_ask_full(const AppComponent& app) {
        if (app.view != SmartView::Chat || !app.pane().openSession)
            return nullptr;
        const auto* asks = app.asks_for(app.pane().openSession->summary.id);
        if (asks == nullptr || asks->empty()) return nullptr;
        return &(*asks)[open_ask_index(app)];
    }

    static int ask_page(const AppComponent& app, const api::PendingAsk& full) {
        return hanabi::ask::clamp_page(full, app.askState.page_of(full.id()));
    }

    // The ask as its current PAGE shows it (hanabi::ask::page_view): every
    // layout, draw and keyboard path reads this. Rebuilt only when the page or
    // the question on it changes -- callers hold a reference to it across
    // helpers that call back in here, so it must not be reassigned under them.
    static const api::PendingAsk* open_ask(const AppComponent& app) {
        const api::PendingAsk* full = open_ask_full(app);
        if (full == nullptr || !hanabi::ask::paged(*full)) return full;
        static api::PendingAsk view;
        static std::string viewKey;
        const int page = ask_page(app, *full);
        std::string key = full->id() + "#" + std::to_string(page) + "/" +
                          std::to_string(full->questions.size());
        if (page < static_cast<int>(full->questions.size())) {
            const auto& q = full->questions[static_cast<std::size_t>(page)];
            key += "|" + q.key + "|" + std::to_string(q.prompt.size()) + "|" +
                   std::to_string(q.options.size()) + "|" +
                   std::to_string(static_cast<int>(q.control));
        }
        key += "|" + full->message;
        if (key != viewKey) {
            view = hanabi::ask::page_view(*full, page);
            viewKey = std::move(key);
        }
        return &view;
    }

    // The body's natural height for a page: its question (or the review),
    // plus the tab row a paged form carries above it.
    static float ask_body_natural(const AppComponent& app,
                                  const api::PendingAsk& pageAsk, int inputLines,
                                  const std::vector<hanabi::ask::QuestionMetrics>& metrics) {
        const api::PendingAsk* full = open_ask_full(app);
        if (full == nullptr || !hanabi::ask::paged(*full) ||
            full->id() != pageAsk.id())
            return hanabi::ask::body_h(pageAsk, inputLines, metrics);
        const int page = ask_page(app, *full);
        const float base = hanabi::ask::is_review(*full, page)
                               ? hanabi::ask::review_h(*full)
                               : hanabi::ask::body_h(pageAsk, inputLines, metrics);
        return base + hanabi::ask::kTabsH;
    }

    static constexpr float kComposerBaseH = 98.0f;
    static constexpr float kAskMinTranscriptH = 120.0f;
    static constexpr float kAskMinCardW = 240.0f;
    static constexpr float kAskActionW = 96.0f;
    static constexpr float kAskActionGap = 8.0f;
    static constexpr float kAskScrollbarW = 10.0f;
    static constexpr float kAskArityW = 64.0f;

    static float ask_arity_w(float rowW) {
        if (rowW < kAskArityW * 2.5f) return 0.0f;
        return kAskArityW;
    }
    static constexpr float kAskOptionInset = 26.0f;

    static float ask_option_text_w(float bodyTextW) {
        return bodyTextW - kAskOptionInset * 2.0f;
    }
    static constexpr const char* kAskFileHint =
        "A file cannot be attached from hanabi.";
    static constexpr const char* kAskChildUnknownHint =
        "Couldn't reach the sub-agent — answer this in its own thread.";
    static constexpr const char* kAskChildFileHint =
        "This one may take a file — answer it in the sub-agent's thread.";
    // The reading column both the transcript and the composer centre on:
    // the transcript-width setting's column, capped at the pane. "full" is
    // the pane itself. (Was a fixed 768; the reference's TranscriptWidth.)
    static constexpr float kComposerReadCol = 768.0f;
    static float read_column(float paneW) {
        const std::string& tw = Settings::get().get_transcript_width();
        if (tw == "full") return paneW;
        if (tw == "wide") return hanabi::reading_column::fixed(paneW, hanabi::reading_column::kWide);
        if (tw == "comfortable") return std::min(paneW, kComposerReadCol);
        return hanabi::reading_column::fit(paneW);
    }
    static constexpr float kComposerColInset = 12.0f;

    static std::string ask_retry_label(api::AskAction failed,
                                       const std::string& submitLabel,
                                       const std::string& declineLabel) {
        switch (failed) {
            case api::AskAction::Accept: return submitLabel;
            case api::AskAction::Decline: return declineLabel;
            case api::AskAction::Cancel: return "Escape";
        }
        return submitLabel;
    }

    static void ask_set_tab_stop(Entity& e, bool focusable) {
        const bool skipping = e.has<afterhours::ui::SkipWhenTabbing>();
        if (focusable && skipping)
            e.removeComponent<afterhours::ui::SkipWhenTabbing>();
        else if (!focusable && !skipping)
            e.addComponent<afterhours::ui::SkipWhenTabbing>();
    }

    static bool ask_theme_is_dark() { return theme::is_dark(); }

    // A disabled action keeps its SHAPE: the raised hairline, halved toward
    // the card. Halving the window hairline (#262F38) gave an edge the same
    // colour as the card under the reference palette, so a disabled pair --
    // the unanswerable-backend card's Approve/Deny -- drew no buttons at all.
    static theme::Color ask_disabled_border() {
        const theme::Color c = theme::border_raised();
        const theme::Color bg = theme::panel_bg_2();
        const auto mix = [](unsigned char a, unsigned char b) {
            return static_cast<unsigned char>((static_cast<int>(a) + b) / 2);
        };
        return theme::Color{mix(c.r, bg.r), mix(c.g, bg.g), mix(c.b, bg.b),
                            c.a};
    }

    static void draw_ask_action_label(RectangleType r, const std::string& text,
                                      theme::Color ink) {
        const float px = theme::type::SM;
        const float w = theme::text_px(text.c_str(), px);
        const float x = r.x + (r.width - w) * 0.5f;
        const float y = r.y + (r.height - px) * 0.5f;
        afterhours::draw_text(text.c_str(), x, y, px, ink);
    }

    static theme::Color ask_disabled_ink() {
        return theme::ask_action_disabled_ink();
    }

    static theme::Color ask_enabled_action_ink() {
        return theme::ask_action_enabled_ink();
    }

    static int ask_action_count(const AppComponent& app) {
        if (!app.pane().openSession) return 2;
        const auto* all = app.asks_for(app.pane().openSession->summary.id);
        return (all != nullptr && all->size() > 1) ? 3 : 2;
    }

    static float ask_action_w(const AppComponent& app) {
        const float n = static_cast<float>(ask_action_count(app));
        const float inner = ask_text_w(app);
        const float each = (inner - kAskActionGap * (n - 1.0f)) / n;
        if (each >= kAskActionW) return kAskActionW;
        return each < 1.0f ? 1.0f : each;
    }

    static float ask_card_w(const AppComponent& app) {
        const float paneW = app.lastComposerPaneW > 0.0f
                                ? app.lastComposerPaneW
                                : hanabi::viewport::width();
        float gutter = (paneW - read_column(paneW)) * 0.5f + kComposerColInset;
        if (gutter < kContentInset) gutter = kContentInset;
        const float w = paneW - gutter * 2.0f;
        const float widest = paneW - kContentInset * 2.0f;
        const float want = kAskMinCardW < widest ? kAskMinCardW : widest;
        return w < want ? want : w;
    }

    static float ask_text_w(const AppComponent& app) {
        return ask_card_w(app) - hanabi::ask::kPad * 2.0f;
    }

    static int ask_message_lines(const api::PendingAsk& ask, float textW) {
        if (ask.message.empty()) return 0;
        return hanabi::ask::clamp_message_lines(
            ask_wrap_lines(ask.message, textW));
    }

    static std::string ask_input_text(const api::PendingAsk& ask) {
        return api::elicitation::capped_input(ask.input);
    }

    // The approval body reserves height for exactly the spans that will be
    // DRAWN, by asking the same wrapper the draw asks.
    //
    // Count and spans share one core now (the library breaks an over-wide
    // word itself at cc889090), but the history is why this asks for the
    // spans: count_lines() used to leave an over-long word whole while the
    // draw split it. A command line is nothing BUT over-long words, so the
    // two disagreed by
    // a factor of two: at 340x620 the longapproval fixture reserved 8 lines
    // and the span list had 16, so render_ask_wrapped() ellipsised at line 8
    // and `--allow-outside-workspace` was never on screen -- with Approve
    // enabled, because the body reported itself as fitting.
    //
    // One wrapper, one answer. Height, scroll extent and tooShort all come
    // from this count, so none of them can disagree with the glyphs.
    static int ask_input_lines(const api::PendingAsk& ask, float textW) {
        if (ask.kind != api::AskKind::Approval || ask.input.empty()) return 0;
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        ask_wrap_spans(ask_input_text(ask), textW, spans);
        return spans.empty() ? 1 : static_cast<int>(spans.size());
    }

    static void ask_wrap_spans(
        const std::string& text, float textW,
        std::vector<std::pair<std::size_t, std::size_t>>& out) {
        using Spans = std::vector<std::pair<std::size_t, std::size_t>>;
        constexpr std::size_t kAskSpanEntries = 64;
        static hanabi::text::TextKeyCache<Spans> memo(kAskSpanEntries);
        if (const Spans* hit = memo.find(text, textW, theme::type::SM)) {
            hanabi::prof::tick("cache.ask_spans_hit");
            out = *hit;
            return;
        }
        hanabi::prof::tick("cache.ask_spans_miss");
        hanabi::text::wrapped_line_spans(
            text, text_wrap_width(textW),
            [](const std::string& s) {
                return afterhours::ui::measure_text_line(
                           s, afterhours::ui::UIComponent::DEFAULT_FONT,
                           theme::type::SM)
                    .x;
            },
            out);
        memo.put(text, textW, theme::type::SM, out);
        hanabi::prof::gauge("cache.ask_spans_entries", memo.size());
    }

    static int ask_wrap_lines(const std::string& text, float textW) {
        if (text.empty()) return 1;
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        ask_wrap_spans(text, textW, spans);
        return spans.empty() ? 1 : static_cast<int>(spans.size());
    }

    static int ask_note_lines(const std::string& note, float textW) {
        if (note.empty()) return 1;
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        ask_wrap_spans(note, textW, spans);
        return hanabi::ask::clamp_note_lines(
            spans.empty() ? 1 : static_cast<int>(spans.size()));
    }

    static std::string ask_wrapped_line(
        const std::string& text,
        const std::vector<std::pair<std::size_t, std::size_t>>& spans,
        std::size_t index) {
        if (index >= spans.size()) return std::string();
        return text.substr(spans[index].first,
                           spans[index].second - spans[index].first);
    }

    static const std::vector<hanabi::ask::QuestionMetrics>& ask_metrics(
        const api::PendingAsk& ask, float textW) {
        static std::string memoId;
        static float memoW = -1.0f;
        static unsigned memoEpoch = 0;
        static std::vector<hanabi::ask::QuestionMetrics> memo;
        const unsigned epoch = hanabi::text::font_epoch();
        const std::string key = hanabi::ask::metrics_key(ask);
        if (memoW == textW && memoEpoch == epoch && memoId == key) {
            hanabi::prof::tick("cache.ask_metrics_hit");
            return memo;
        }
        hanabi::prof::tick("cache.ask_metrics_miss");
        memoId = key;
        memoW = textW;
        memoEpoch = epoch;
        memo = build_ask_metrics(ask, textW);
        return memo;
    }

    static std::vector<hanabi::ask::QuestionMetrics> build_ask_metrics(
        const api::PendingAsk& ask, float textW) {
        std::vector<hanabi::ask::QuestionMetrics> out;
        if (ask.kind == api::AskKind::Approval) return out;
        out.reserve(ask.questions.size());
        for (const api::AskQuestion& q : ask.questions) {
            hanabi::ask::QuestionMetrics m;
            m.arity_stacked = ask_arity_w(textW) <= 0.0f;
            m.prompt_lines = hanabi::ask::clamp_prompt_lines(
                ask_wrap_lines(q.prompt, textW - ask_arity_w(textW)));
            m.option_lines.reserve(q.options.size());
            for (const api::AskOption& o : q.options)
                m.option_lines.push_back(hanabi::ask::clamp_option_lines(
                    ask_wrap_lines(ask_option_text(o),
                                   ask_option_text_w(textW))));
            out.push_back(std::move(m));
        }
        return out;
    }

    static std::string ask_option_text(const api::AskOption& o) {
        return o.detail.empty() ? o.label : o.label + "  —  " + o.detail;
    }

    static bool ask_can_resolve(const AppComponent& app) {
        return app.client != nullptr && app.client->supports_resolve_ask();
    }

    static bool ask_expired(const AppComponent& app,
                            const api::PendingAsk& ask) {
        const auto at = app.askState.seenAt.find(ask.id());
        if (at == app.askState.seenAt.end()) return false;
        return hanabi::ask::expired_at(
            ask.timeout_ms, at->second,
            static_cast<int64_t>(std::time(nullptr)), ask.deadline_unix_ms);
    }

    // The whole ask a page belongs to (or the ask itself when it is not one
    // page of the open form): the note speaks for the form, not the page.
    static const api::PendingAsk& whole_of(const AppComponent& app,
                                           const api::PendingAsk& ask) {
        const api::PendingAsk* full = open_ask_full(app);
        return full != nullptr && full->id() == ask.id() ? *full : ask;
    }

    static bool ask_note_shown(const AppComponent& app,
                               const api::PendingAsk& page) {
        const api::PendingAsk& ask = whole_of(app, page);
        if (!ask_can_resolve(app)) return true;
        if (ask_expired(app, ask)) return true;
        if (!app.askState.errorText.empty() &&
            app.askState.errorId == ask.id())
            return true;
        if (app.askState.busyId == ask.id()) return true;
        if (ask.has_file_question()) return true;
        const auto known = app.askState.answers.find(ask.id());
        const api::AskAnswer empty;
        return hanabi::ask::submit_blocked(
            ask, known == app.askState.answers.end() ? empty : known->second);
    }

    static bool ask_tight_row(const AppComponent& app,
                              const api::PendingAsk& ask) {
        const float actionW = ask_action_w(app);
        const auto fits = [actionW](const char* a, const char* b) {
            const float pad = 12.0f;
            return theme::text_px(a, theme::type::SM) + pad <= actionW &&
                   theme::text_px(b, theme::type::SM) + pad <= actionW;
        };
        return ask.kind == api::AskKind::Approval ? !fits("Approve", "Deny")
                                                  : !fits("Submit", "Decline");
    }

    static std::string ask_submit_label(const AppComponent& app,
                                        const api::PendingAsk& ask) {
        const bool tight = ask_tight_row(app, ask);
        if (ask.kind == api::AskKind::Approval)
            return tight ? "OK" : "Approve";
        return tight ? "Send" : "Submit";
    }

    static std::string ask_decline_label(const AppComponent& app,
                                         const api::PendingAsk& ask) {
        const bool tight = ask_tight_row(app, ask);
        if (ask.kind == api::AskKind::Approval) return tight ? "No" : "Deny";
        return tight ? "Skip" : "Decline";
    }

    static std::string ask_note_text(const AppComponent& app,
                                     const api::PendingAsk& page,
                                     bool tooShort) {
        const api::PendingAsk& ask = whole_of(app, page);
        const std::string askId = ask.id();
        if (app.askState.busyId == askId) return "Sending your answer…";
        if (!ask_can_resolve(app))
            return "This backend cannot answer an agent's question.";
        if (ask_expired(app, ask))
            return "This question timed out — the agent stopped waiting.";
        if (!app.askState.errorText.empty() && app.askState.errorId == askId)
            return app.askState.errorText + " — press " +
                   ask_retry_label(app.askState.errorAction,
                                   ask_submit_label(app, ask),
                                   ask_decline_label(app, ask)) +
                   " to try again.";
        if (tooShort)
            return "Too short to show the questions — make the window taller.";
        const auto known = app.askState.answers.find(askId);
        const api::AskAnswer none;
        const api::AskAnswer& answer =
            known == app.askState.answers.end() ? none : known->second;
        if (hanabi::ask::submit_blocked(ask, answer))
            return hanabi::ask::with_file_caveat(
                ask, hanabi::ask::blocked_reason(ask));
        return hanabi::ask::with_file_caveat(ask, std::string());
    }

    static theme::Color ask_note_ink(const AppComponent& app,
                                     const api::PendingAsk& ask,
                                     bool tooShort) {
        if (app.askState.busyId == ask.id()) return theme::text_secondary();
        if (!ask_can_resolve(app)) return theme::text_secondary();
        if (ask_expired(app, ask)) return theme::status_blocked();
        if (!app.askState.errorText.empty() &&
            app.askState.errorId == ask.id())
            return theme::status_blocked();
        if (tooShort) return theme::status_blocked();
        return theme::text_secondary();
    }

    static int ask_note_lines_for(const AppComponent& app,
                                  const api::PendingAsk& ask, bool tooShort) {
        if (!ask_note_shown(app, ask)) return 1;
        return ask_note_lines(ask_note_text(app, ask, tooShort),
                              ask_text_w(app));
    }

    static float ask_height_budget(const AppComponent& app) {
        const float contentH = app.lastPaneContentH > 0.0f
                                   ? app.lastPaneContentH
                                   : hanabi::viewport::height();
        const float chrome = app.lastComposerChromeH > 0.0f
                                 ? app.lastComposerChromeH
                                 : kComposerBaseH;
        float budget = contentH - chrome - kAskMinTranscriptH - 8.0f;
        const float withoutTranscript = contentH - chrome - 8.0f;
        if (budget < hanabi::ask::kMinBodyH)
            budget = withoutTranscript < hanabi::ask::kMinBodyH
                         ? withoutTranscript
                         : hanabi::ask::kMinBodyH;
        const api::PendingAsk* ask = open_ask(app);
        const float floor =
            ask == nullptr
                ? 0.0f
                : hanabi::ask::irreducible_h(
                      *ask, ask_note_lines_for(app, *ask, false));
        if (budget < floor) budget = floor;
        return budget < 0.0f ? 0.0f : budget;
    }

    static float ask_body_text_w(const AppComponent& app,
                                 const api::PendingAsk& ask) {
        static std::string memoId;
        static float memoTextW = -1.0f;
        static float memoBudget = -1.0f;
        static unsigned memoEpoch = 0;
        static float memo = 0.0f;
        const float textW = ask_text_w(app);
        const unsigned epoch = hanabi::text::font_epoch();
        const float chrome = hanabi::ask::chrome_h(
            ask, ask_message_lines(ask, textW), ask_note_shown(app, ask),
            ask_note_lines_for(app, ask, false));
        const float budget = ask_height_budget(app) - chrome;
        if (memoTextW == textW && memoBudget == budget &&
            memoEpoch == epoch && memoId == ask.id())
            return memo;
        const float narrow = textW - kAskScrollbarW;
        const float natural = ask_body_natural(
            app, ask, ask_input_lines(ask, narrow), ask_metrics(ask, narrow));
        memoId = ask.id();
        memoTextW = textW;
        memoBudget = budget;
        memoEpoch = epoch;
        memo = natural > budget ? narrow : textW;
        return memo;
    }

    struct AskLayout {
        int noteLines = 1;
        int messageLines = 0;
        float chromeH = 0.0f;
        float bodyNaturalH = 0.0f;
        float bodyH = 0.0f;
        bool tooShort = false;
    };

    static AskLayout ask_layout(const AppComponent& app,
                                const api::PendingAsk& ask) {
        const float textW = ask_text_w(app);
        const float bodyTextW = ask_body_text_w(app, ask);
        const bool showNote = ask_note_shown(app, ask);
        const float budget = ask_height_budget(app);
        const int wantedMessageLines = ask_message_lines(ask, textW);
        AskLayout out;
        out.bodyNaturalH = ask_body_natural(
            app, ask, ask_input_lines(ask, bodyTextW), ask_metrics(ask, bodyTextW));
        for (int pass = 0; pass < 3; ++pass) {
            out.noteLines = ask_note_lines_for(app, ask, out.tooShort);
            out.messageLines = hanabi::ask::message_lines_for(
                ask, wantedMessageLines, showNote, out.noteLines, budget);
            out.chromeH = hanabi::ask::chrome_h(ask, out.messageLines, showNote,
                                                out.noteLines);
            out.bodyH = hanabi::ask::body_view_h(out.bodyNaturalH,
                                                 budget - out.chromeH);
            const bool next =
                hanabi::ask::body_too_short(out.bodyH, out.bodyNaturalH);
            if (next == out.tooShort || pass == 2) break;
            out.tooShort = next;
        }
        return out;
    }

    // The card's height is the layout's: chrome plus the body's view, the
    // same two numbers render_ask_card draws with (hanabi::ask::card_h is the
    // same arithmetic over the whole ask, which a paged form no longer draws).
    static float ask_card_h(const AppComponent& app) {
        const api::PendingAsk* ask = open_ask(app);
        if (ask == nullptr) return 0.0f;
        const AskLayout layout = ask_layout(app, *ask);
        return layout.chromeH + layout.bodyH + 8.0f;
    }

    static void draw_ask_glyph(RectangleType r, api::AskControl control,
                               bool on) {
        const float cx = r.x + 12.0f;
        const float cy = r.y + r.height * 0.5f;
        const theme::Color ink = on ? theme::accent() : theme::text_secondary();
        if (control == api::AskControl::Multi) {
            afterhours::draw_rectangle_outline(
                RectangleType{cx - 5.5f, cy - 5.5f, 11.0f, 11.0f}, ink);
            if (on) {
                afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy},
                                         afterhours::vec2{cx - 1.0f, cy + 2.5f},
                                         1.6f, ink);
                afterhours::draw_line_ex(afterhours::vec2{cx - 1.0f, cy + 2.5f},
                                         afterhours::vec2{cx + 3.5f, cy - 3.0f},
                                         1.6f, ink);
            }
            return;
        }
        afterhours::draw_ring_segment(cx, cy, 4.6f, 5.6f, 0.0f, 360.0f, 24, ink);
        if (on) afterhours::draw_ring_segment(cx, cy, 0.0f, 2.8f, 0.0f, 360.0f,
                                              20, ink);
    }

    void submit_ask(AppComponent& app, const api::PendingAsk& ask,
                    api::AskAction action) {
        if (ask_expired(app, ask)) return;
        if (!app.askState.busyId.empty()) return;
        if (!app.pane().openSession) return;
        if (!app.client || !app.client->supports_resolve_ask()) return;
        if (action == api::AskAction::Accept &&
            hanabi::ask::submit_blocked(ask,
                                        app.askState.answer_for(ask.id())))
            return;
        // An approval the reader cannot SEE is not one they can give. The
        // measured condition for that is the layout's own tooShort -- the
        // body view is smaller than one option row, so the card is drawing
        // "Too short to show the questions" where the command should be.
        //
        // This used to ask input_unreadable(), which compared the widest
        // wrapped span against the column it was wrapped to. Spans wrapped to
        // a column always fit inside it, so the answer was false on every
        // input this app can build, and Approve stayed live behind it.
        if (action == api::AskAction::Accept && ask_layout(app, ask).tooShort)
            return;
        app.requestAskSessionId = app.pane().openSession->summary.id;
        app.requestAsk = ask;
        app.requestAskAction = action;
    }

    static void scroll_ask_cursor_into_view(Entity& body,
                                            const std::string& rowName) {
        if (!body.has<afterhours::ui::HasScrollView>()) return;
        auto& sv = body.get<afterhours::ui::HasScrollView>();
        const auto& bodyBox = body.get<afterhours::ui::UIComponent>();
        std::vector<afterhours::EntityID> pending(bodyBox.children.begin(),
                                                  bodyBox.children.end());
        while (!pending.empty()) {
            const auto childId = pending.back();
            pending.pop_back();
            auto opt = afterhours::ui::UICollectionHolder::getEntityForID(childId);
            if (!opt.valid() || !opt->has<afterhours::ui::UIComponent>())
                continue;
            const auto& box = opt->get<afterhours::ui::UIComponent>();
            if (!opt->has<afterhours::ui::UIComponentDebug>() ||
                opt->get<afterhours::ui::UIComponentDebug>().name_value !=
                    rowName) {
                pending.insert(pending.end(), box.children.begin(),
                               box.children.end());
                continue;
            }
            const auto row = box.rect();
            const auto view = bodyBox.rect();
            const float top = row.y - view.y + sv.scroll_offset.y;
            const float bottom = top + row.height;
            if (top < sv.scroll_target.y)
                sv.scroll_target.y = top;
            else if (bottom > sv.scroll_target.y + view.height)
                sv.scroll_target.y = bottom - view.height;
            return;
        }
    }

    afterhours::EntityID ask_row_id(const std::string& question,
                                    const std::string& option) const {
        for (const AskRowId& row : askRowIds_)
            if (*row.question == question && *row.option == option)
                return row.id;
        return 0;
    }

    void drive_ask_keyboard(UIContext<InputAction>& ctx, AppComponent& app,
                            const api::PendingAsk& ask, Entity* body,
                            bool widgetOwnsEnter, bool keysLive) {
        if (!keysLive) return;
        if (hanabi::keys::cmd_down() || hanabi::keys::shift_down() ||
            hanabi::keys::ctrl_down() || hanabi::keys::option_down())
            return;
        if (!app.askState.busyId.empty()) return;
        auto& cursor = app.askState.cursor_for(ask.id());
        auto& answer = app.askState.answer_for(ask.id());
        const bool editing = ecs::any_text_field_focused();
        if (!editing) {
            if (app.arrow == ArrowIntent::Ask) {
                const bool moved =
                    hanabi::keys::pressed(hanabi::keys::kDown) ||
                    hanabi::keys::pressed(hanabi::keys::kUp);
                if (hanabi::keys::pressed(hanabi::keys::kDown))
                    hanabi::ask::move_cursor(ask, &cursor, 1);
                if (hanabi::keys::pressed(hanabi::keys::kUp))
                    hanabi::ask::move_cursor(ask, &cursor, -1);
                if (moved && cursor.set()) {
                    if (body != nullptr)
                        scroll_ask_cursor_into_view(
                            *body, "ask_option_" + cursor.question + "_" +
                                       std::to_string(hanabi::ask::option_index(
                                           ask, cursor)));
                    if (const afterhours::EntityID rowId =
                            ask_row_id(cursor.question, cursor.option))
                        ctx.set_focus(rowId);
                }
            }
            if (hanabi::keys::pressed(hanabi::keys::kSpace))
                hanabi::ask::toggle_at_cursor(ask, cursor, &answer);
        }
        if (app.activate == ActivateIntent::Ask && !widgetOwnsEnter) {
            askEnterRow_ = ask_row_id(cursor.question, cursor.option);
            // "Is anything still unanswered" is the whole form's question;
            // the cursor can only be on this page's rows either way.
            const api::PendingAsk* wholeAsk = open_ask_full(app);
            const api::PendingAsk& intentAsk =
                wholeAsk != nullptr && wholeAsk->id() == ask.id() ? *wholeAsk : ask;
            switch (hanabi::ask::return_intent(
                intentAsk, answer, editing ? hanabi::ask::Cursor{} : cursor)) {
                case hanabi::ask::ReturnIntent::Submit: {
                    // On a paged form Return does what the primary button
                    // says: Next turns the page, Submit sends the whole form.
                    const api::PendingAsk* whole = open_ask_full(app);
                    const api::PendingAsk& sendable =
                        whole != nullptr && whole->id() == ask.id() ? *whole : ask;
                    const int at = ask_page(app, sendable);
                    if (hanabi::ask::primary_action(sendable, at) ==
                        hanabi::ask::Primary::Next) {
                        app.askState.pages[ask.id()] = at + 1;
                        cursor.clear();
                        askFocusPrimary_ = true;
                    } else {
                        submit_ask(app, sendable, api::AskAction::Accept);
                    }
                    break;
                }
                case hanabi::ask::ReturnIntent::PickAtCursor:
                    if (!editing)
                        hanabi::ask::toggle_at_cursor(ask, cursor, &answer);
                    break;
                case hanabi::ask::ReturnIntent::Ignore:
                    break;
            }
        }
    }

    void render_ask_wrapped(UIContext<InputAction>& ctx, Entity& parent,
                            int keyBase, const std::string& text, int lines,
                            float textW, float lineH, theme::Color ink,
                            const std::string& name,
                            bool selectable = false, float gap = 0.0f) {
        if (lines <= 0) return;
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        ask_wrap_spans(text, textW, spans);
        for (int li = 0; li < lines; ++li) {
            const bool last = li == lines - 1;
            const bool cut = last && spans.size() > static_cast<size_t>(lines);
            std::string line =
                ask_wrapped_line(text, spans, static_cast<size_t>(li));
            if (cut) line = hanabi::ask::with_ellipsis(line);
            auto rowCfg = ComponentConfig{}
                    .with_label(line)
                    .with_size(ComponentSize{percent(1.0f), pixels(lineH)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(cut ? TextOverflow::Ellipsis
                                            : TextOverflow::Clip)
                    .with_debug_name(name + "_" + std::to_string(li));
            // Line spacing over 100% opens the room BETWEEN lines only.
            if (li > 0 && gap > 0.0f)
                rowCfg = rowCfg.with_margin(Margin{.top = pixels(gap)});
            auto row = div(ctx, mk(parent, keyBase + li), rowCfg);
            if (selectable)
                selectable_text(ctx, row.ent(), line, theme::type::SM);
        }
    }

    void render_ask_card(UIContext<InputAction>& ctx,
                         afterhours::ui::imm::ElementResult& bar,
                         AppComponent& app, float gutter) {
        const api::PendingAsk* found = open_ask(app);
        app.askOnScreen = found != nullptr;
        if (found == nullptr) {
            app.askFocused = false;
            return;
        }
        const api::PendingAsk& ask = *found;
        // `ask` is the PAGE (one question of a paged form); `full` is what
        // sends and what "anything left unanswered" reads.
        const api::PendingAsk& full = *open_ask_full(app);
        const bool pagedForm = hanabi::ask::paged(full);
        const int page = ask_page(app, full);
        const bool reviewPage = hanabi::ask::is_review(full, page);
        const std::string askId = ask.id();
        const bool busy = app.askState.busyId == askId;
        const bool approval = ask.kind == api::AskKind::Approval;
        auto& answer = app.askState.answer_for(askId);
        auto& cursor = app.askState.cursor_for(askId);
        const bool blocked = hanabi::ask::submit_blocked(full, answer);
        const bool answerable = ask_can_resolve(app);
        const bool showNote = ask_note_shown(app, ask);
        const float cardW = ask_card_w(app);
        const float textW = ask_text_w(app);
        const float bodyTextW = ask_body_text_w(app, ask);
        const int inputLines = ask_input_lines(ask, bodyTextW);
        const auto& metrics = ask_metrics(ask, bodyTextW);
        const AskLayout layout = ask_layout(app, ask);
        const int messageLines = layout.messageLines;
        askRowIds_.clear();
        const float chromeH = layout.chromeH;
        const float bodyNaturalH = layout.bodyNaturalH;
        const float bodyH = layout.bodyH;
        bool clicked = false;

        auto card = div(ctx, mk(bar.ent(), 7),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(cardW),
                                         pixels(chromeH + bodyH)})
                .with_margin(Margin{.top = pixels(8), .left = pixels(gutter)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(hanabi::ask::kPad),
                                      .right = pixels(hanabi::ask::kPad),
                                      .bottom = pixels(hanabi::ask::kPad),
                                      .left = pixels(hanabi::ask::kPad)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::accent(), pixels(1.0f))
                .with_corner_radius(8.0f)
                .with_debug_name("ask_card"));

        hanabi::prof::tick("ask.cards_drawn");
        if (bodyNaturalH > bodyH) hanabi::prof::tick("ask.cards_scrolling");

        const auto* asks = app.asks_for(app.pane().openSession->summary.id);
        std::string head = hanabi::ask::head_text(ask);
        if (asks != nullptr && asks->size() > 1)
            head += "  ·  " + std::to_string(open_ask_index(app) + 1) +
                    " of " + std::to_string(asks->size());
        if (!ask.tool.empty()) head += "  ·  " + ask.tool;
        div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_label(head)
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::ask::kHeadH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::accent())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("ask_head"));

        render_ask_wrapped(ctx, card.ent(), 2, ask.message, messageLines, textW,
                           hanabi::ask::kMessageH, theme::text_primary(),
                           "ask_message");

        const bool tooShort = layout.tooShort;

        const auto* tabStrip = find_singleton<TabStripComponent>();
        const bool tabMenu = tabStrip != nullptr && tabStrip->menuOpen;
        const bool keysLive = ecs::ask_keys_live(app, tabMenu);
        const bool inputLive = ecs::ask_input_live(app, tabMenu);

        auto body = div(ctx, mk(card.ent(), 10),
            preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f), pixels(bodyH)})
                .with_transparent_bg()
                .with_padding(Padding{.top = pixels(0),
                                      .right = pixels(textW - bodyTextW),
                                      .bottom = pixels(0),
                                      .left = pixels(0)})
                .with_debug_name("ask_body"));
        hanabi::apply_scroll_prefs(body.ent());

        auto content = div(ctx, mk(body.ent(), 11),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(bodyNaturalH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("ask_body_content"));

        int key = 20;
        // The tab row of a paged form: one tab per question (a check when it
        // has an answer) and the Submit tab, which is the review page.
        if (pagedForm && !tooShort) {
            auto strip = div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::kTabsH)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_debug_name("ask_tabs"));
            const int tabs = hanabi::ask::page_count(full);
            // Every tab stays inside the card: at a narrow width the row
            // shrinks to numbers (and R for the review page) rather than
            // pushing the last tabs -- the Submit one among them -- off the
            // card's edge.
            const float tabW = std::max(
                14.0f, (bodyTextW - 4.0f * static_cast<float>(tabs - 1)) /
                           static_cast<float>(tabs));
            const bool compactTabs = tabW < 64.0f;
            for (int t = 0; t < tabs; ++t) {
                const bool reviewTab = t == tabs - 1;
                std::string title;
                std::string dbg;
                if (reviewTab) {
                    title = compactTabs ? "R" : "Submit";
                    dbg = "ask_tab_submit";
                } else {
                    const auto& q = full.questions[static_cast<std::size_t>(t)];
                    title = std::to_string(t + 1);
                    if (!compactTabs)
                        title += "  " + hanabi::ask::tab_title(q.prompt);
                    if (hanabi::ask::answered(q, answer))
                        title += compactTabs ? "\xe2\x9c\x93" : "  \xe2\x9c\x93";
                    dbg = "ask_tab_" + q.key;
                }
                const bool on = t == page;
                auto tab = button(ctx, mk(strip.ent(), t),
                    ComponentConfig{}
                        .with_label(title)
                        .with_size(ComponentSize{pixels(tabW), pixels(24)})
                        .with_margin(Margin{.left = pixels(t == 0 ? 0.0f : 4.0f)})
                        .with_custom_background(on ? theme::accent_soft()
                                                   : theme::Color{0, 0, 0, 0})
                        .with_border(on ? theme::accent() : theme::border_raised(),
                                     pixels(1.0f))
                        .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                        .with_custom_text_color(on ? theme::text_primary()
                                                   : theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_padding(compactTabs
                                          ? Padding{.top = pixels(0), .right = pixels(0),
                                                    .bottom = pixels(0), .left = pixels(0)}
                                          : Padding{.top = pixels(0), .right = pixels(6),
                                                    .bottom = pixels(0), .left = pixels(6)})
                        .with_text_overflow(compactTabs ? TextOverflow::Clip
                                                        : TextOverflow::Ellipsis)
                        .with_corner_radius(6.0f)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_disabled(!inputLive)
                        .with_debug_name(dbg));
                if (tab && inputLive && t != page) {
                    app.askState.pages[askId] = t;
                    cursor.clear();
                    clicked = true;
                }
            }
        }
        if (reviewPage && !tooShort) {
            // Every answer read back before anything is sent.
            for (std::size_t qi = 0; qi < full.questions.size(); ++qi) {
                const auto& q = full.questions[qi];
                const bool has = hanabi::ask::answered(q, answer);
                auto row = div(ctx, mk(content.ent(), key++),
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(hanabi::ask::kReviewRowH)})
                        .with_flex_direction(FlexDirection::Column)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_padding(Padding{.top = pixels(6)})
                        .with_transparent_bg()
                        .with_debug_name("ask_review_" + q.key));
                div(ctx, mk(row.ent(), 1),
                    ComponentConfig{}
                        .with_label(q.prompt)
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(hanabi::ask::kNoteH)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("ask_review_prompt_" + q.key));
                div(ctx, mk(row.ent(), 2),
                    ComponentConfig{}
                        .with_label(hanabi::ask::answer_summary(q, answer))
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(hanabi::ask::kNoteH)})
                        .with_transparent_bg()
                        .with_custom_text_color(has ? theme::text_primary()
                                                    : theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("ask_review_answer_" + q.key));
            }
        }
        if (tooShort) {
            div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_label("Too short to show the questions — make the "
                                "window taller.")
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::kNoteH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::status_blocked())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_too_short"));
        } else if (approval) {
            render_ask_wrapped(ctx, content.ent(), key, ask_input_text(ask),
                               inputLines, bodyTextW, hanabi::ask::kNoteH,
                               theme::text_secondary(), "ask_approval_input",
                               /*selectable=*/true);
            key += inputLines;
        } else if (ask.schema_unreadable) {
            div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_label("This build cannot draw the form this "
                                "question uses.")
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::kNoteH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_unreadable"));
        } else if (ask.questions.empty() && !reviewPage) {
            div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_label("This one asks for nothing but an answer.")
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::kNoteH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_no_questions"));
        }

        for (std::size_t qi = 0;
             qi < ask.questions.size() && !approval && !tooShort; ++qi) {
            const api::AskQuestion& q = ask.questions[qi];
            const char* arity = q.control == api::AskControl::Single
                                    ? "Pick one"
                                    : (q.control == api::AskControl::Multi
                                           ? "Pick any"
                                           : "");
            const hanabi::ask::QuestionMetrics& qm =
                metrics[static_cast<std::size_t>(qi)];
            auto promptRow = div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_size(ComponentSize{
                        percent(1.0f),
                        pixels(hanabi::ask::prompt_row_h(qm.prompt_lines))})
                    .with_margin(Margin{.top = pixels(hanabi::ask::kQuestionGap)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg()
                    .with_debug_name("ask_prompt_row_" + q.key));
            auto promptCol = div(ctx, mk(promptRow.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{
                        pixels(bodyTextW - ask_arity_w(bodyTextW)),
                        pixels(hanabi::ask::prompt_row_h(qm.prompt_lines))})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg()
                    .with_debug_name("ask_prompt_" + q.key));
            render_ask_wrapped(ctx, promptCol.ent(), 1, q.prompt,
                               qm.prompt_lines,
                               bodyTextW - ask_arity_w(bodyTextW),
                               hanabi::ask::kOptionLineH,
                               theme::text_secondary(),
                               "ask_prompt_line_" + q.key);
            if (*arity != '\0' && ask_arity_w(bodyTextW) > 0.0f)
                div(ctx, mk(promptRow.ent(), 2),
                    ComponentConfig{}
                        .with_label(arity)
                        .with_size(ComponentSize{
                            pixels(ask_arity_w(bodyTextW)),
                            pixels(hanabi::ask::kOptionLineH)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Right)
                        .with_debug_name("ask_arity_" + q.key));
            if (*arity != '\0' && ask_arity_w(bodyTextW) <= 0.0f)
                div(ctx, mk(content.ent(), key++),
                    ComponentConfig{}
                        .with_label(arity)
                        .with_size(ComponentSize{
                            percent(1.0f),
                            pixels(hanabi::ask::kOptionLineH)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_debug_name("ask_arity_" + q.key));

            if (q.control == api::AskControl::File && ask.file_answerable()) {
                // A file the reader picks rides the answer inline
                // (api/ask_file.h): Choose File..., then what was picked or
                // why it could not be.
                auto row = div(ctx, mk(content.ent(), key++),
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f), pixels(hanabi::ask::kFieldH)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_debug_name("ask_file_row_" + q.key));
                if (button(ctx, mk(row.ent(), 1),
                           ComponentConfig{}
                               .with_label("Choose File\xe2\x80\xa6")
                               .with_size(ComponentSize{pixels(110.0f), pixels(hanabi::ask::kFieldH - 4.0f)})
                               .with_custom_background(theme::panel_bg_2())
                               .with_border(theme::border_raised(), pixels(1.0f))
                               .with_corner_radius(6.0f)
                               .with_font_size(theme::type::SM)
                               .with_disabled(!inputLive)
                               .with_debug_name("ask_file_pick_" + q.key))) {
                    std::string path;
                    if (const char* forced = std::getenv("HANABI_PICK_FILE_TEST");
                        forced != nullptr && *forced != '\0') {
                        path = forced;
                    } else if (!hanabi::links::headless()) {
                        char buf[1024];
                        if (native_pick_file("Choose", buf, sizeof(buf))) path = buf;
                    }
                    if (!path.empty()) {
                        auto staged = api::ask_file::stage(ask, path);
                        if (staged.ok) {
                            answer.files[q.key] = std::move(staged.value);
                            answer.file_refusals.erase(q.key);
                        } else {
                            answer.files.erase(q.key);
                            answer.file_refusals[q.key] = staged.error;
                        }
                    }
                }
                std::string shown = "No file chosen";
                bool refused = false;
                if (const auto f = answer.files.find(q.key); f != answer.files.end()) {
                    const std::size_t kb = (f->second.size_bytes + 1023) / 1024;
                    shown = f->second.name + " \xc2\xb7 " + std::to_string(kb) + " KB";
                } else if (const auto r = answer.file_refusals.find(q.key);
                           r != answer.file_refusals.end()) {
                    shown = r->second;
                    refused = true;
                }
                div(ctx, mk(row.ent(), 2),
                    ComponentConfig{}
                        .with_label(shown)
                        .with_size(ComponentSize{percent(1.0f), pixels(hanabi::ask::kFieldH)})
                        .with_margin(Margin{.left = pixels(8)})
                        .with_transparent_bg()
                        .with_custom_text_color(refused ? theme::ask_caveat_ink()
                                                        : theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("ask_file_" + q.key));
                continue;
            }
            if (q.control == api::AskControl::File) {
                div(ctx, mk(content.ent(), key++),
                    ComponentConfig{}
                        .with_label(ask.child_session.empty()
                                        ? kAskFileHint
                                        : (ask.child_keys_unknown
                                               ? kAskChildUnknownHint
                                               : kAskChildFileHint))
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(hanabi::ask::kNoteH)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::ask_caveat_ink())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("ask_file_" + q.key));
                continue;
            }

            if (q.control == api::AskControl::Text) {
                hanabi::ui::edged_text_input(
                    ctx, mk(content.ent(), key++), answer.text[q.key],
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(hanabi::ask::kFieldH)})
                        .with_border(theme::border_raised(), pixels(1.0f))
                        .with_corner_radius(6.0f)
                        .with_disabled(!inputLive),
                    "ask_text_" + q.key, theme::type::SM);
                continue;
            }

            int oi = 0;
            for (const api::AskOption& option : q.options) {
                const bool on = answer.picked(q.key, option.value);
                const bool atCursor = app.askFocused &&
                                      cursor.question == q.key &&
                                      cursor.option == option.value;
                const int optLines =
                    static_cast<std::size_t>(oi) < qm.option_lines.size()
                        ? qm.option_lines[static_cast<std::size_t>(oi)]
                        : 1;
                auto row = button(ctx, mk(content.ent(), key++),
                    ComponentConfig{}
                        .with_label(optLines > 1 ? std::string()
                                                 : ask_option_text(option))
                        .with_size(ComponentSize{
                            percent(1.0f),
                            pixels(hanabi::ask::option_row_h(optLines))})
                        .with_padding(Padding{.top = pixels(0),
                                              .right = pixels(0),
                                              .bottom = pixels(0),
                                              .left = pixels(0)})
                        .with_transparent_bg()
                        .with_custom_hover_bg(
                            theme::hover_over(theme::panel_bg_2()))
                        .with_custom_text_color(on ? theme::text_primary()
                                                   : theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_alignment(TextAlignment::Left)
                        .with_corner_radius(6.0f)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_disabled(!inputLive)
                        .with_on_draw_fg([on, atCursor, optLines,
                                          control = q.control](RectangleType r) {
                            if (atCursor)
                                afterhours::draw_rectangle_outline(
                                    RectangleType{r.x, r.y, r.width, r.height},
                                    theme::accent());
                            RectangleType gr = r;
                            if (optLines > 1)
                                gr.height = hanabi::ask::kOptionH;
                            draw_ask_glyph(gr, control, on);
                        })
                        .with_debug_name("ask_option_" + q.key + "_" +
                                         std::to_string(oi)));
                if (optLines <= 1 && row.ent().has<afterhours::ui::HasLabel>()) {
                    auto& label = row.ent().get<afterhours::ui::HasLabel>();
                    label.set_text_inset(Vector2Type{26.0f, 0.0f});
                    label.text_x_offset = 21.0f;
                }
                if (optLines > 1) {
                    auto wrapCol = div(ctx, mk(row.ent(), 1),
                        ComponentConfig{}
                            .with_size(ComponentSize{
                                pixels(ask_option_text_w(bodyTextW)),
                                pixels(hanabi::ask::kOptionLineH *
                                       static_cast<float>(optLines))})
                            .with_margin(Margin{.left = pixels(kAskOptionInset)})
                            .with_flex_direction(FlexDirection::Column)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_transparent_bg()
                            .with_debug_name("ask_option_wrap_" + q.key + "_" +
                                             std::to_string(oi)));
                    render_ask_wrapped(ctx, wrapCol.ent(), 1,
                                       ask_option_text(option), optLines,
                                       ask_option_text_w(bodyTextW),
                                       hanabi::ask::kOptionLineH,
                                       on ? theme::text_primary()
                                          : theme::text_secondary(),
                                       "ask_option_line_" + q.key + "_" +
                                           std::to_string(oi));
                }
                askRowIds_.push_back({&q.key, &option.value, row.ent().id});
                ask_set_tab_stop(row.ent(), inputLive && !busy);
                if (row && !busy && inputLive &&
                    row.ent().id != askEnterRow_) {
                    hanabi::ask::toggle(ask, q.key, option.value, &answer);
                    cursor.question = q.key;
                    cursor.option = option.value;
                    clicked = true;
                }
                ++oi;
            }

            if (!q.free_text_key.empty()) {
                div(ctx, mk(content.ent(), key++),
                    ComponentConfig{}
                        .with_label("Or write your own answer  ·  " +
                                    q.free_text_label)
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(hanabi::ask::kNoteH)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("ask_other_label_" + q.key));
                hanabi::ui::edged_text_input(
                    ctx, mk(content.ent(), key++), answer.text[q.free_text_key],
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(hanabi::ask::kFieldH)})
                        .with_border(theme::border_raised(), pixels(1.0f))
                        .with_corner_radius(6.0f)
                        .with_disabled(!inputLive),
                    "ask_other_" + q.key, theme::type::SM);
            }
        }

        const bool tightRow = ask_tight_row(app, ask);
        const std::string submitLabel = ask_submit_label(app, ask);
        const std::string declineLabel = ask_decline_label(app, ask);

        if (showNote) {
            const std::string note = ask_note_text(app, ask, tooShort);
            if (!note.empty()) {
                const theme::Color ink = ask_note_ink(app, ask, tooShort);
                const float noteW = ask_text_w(app);
                const int rows = layout.noteLines;
                auto noteBox = div(ctx, mk(card.ent(), 900),
                    ComponentConfig{}
                        .with_size(ComponentSize{
                            percent(1.0f),
                            pixels(hanabi::ask::kNoteH *
                                   static_cast<float>(rows))})
                        .with_transparent_bg()
                        .with_flex_direction(FlexDirection::Column)
                        .with_debug_name("ask_note"));
                render_ask_wrapped(ctx, noteBox.ent(), 0, note, rows, noteW,
                                   hanabi::ask::kNoteH, ink, "ask_note_line");
            }
        }

        auto actions = div(ctx, mk(card.ent(), 901),
            ComponentConfig{}
                .with_size(ComponentSize{
                    percent(1.0f),
                    pixels(hanabi::ask::kButtonsH - hanabi::ask::kActionsGap)})
                .with_margin(Margin{.top = pixels(hanabi::ask::kActionsGap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("ask_actions"));

        const bool expired = ask_expired(app, ask);
        const bool submitOff = busy || blocked || !answerable || !inputLive ||
                               expired || tooShort;
        // An intermediate question's primary action ADVANCES and never
        // delivers: the answers so far are a draft (the reference's ruling).
        const bool advancing = hanabi::ask::primary_action(full, page) ==
                               hanabi::ask::Primary::Next;
        if (advancing) {
            const bool nextOff = busy || !inputLive || expired || tooShort;
            auto pageNext = button(ctx, mk(actions.ent(), 1),
                ComponentConfig{}
                    .with_label("Next")
                    .with_disabled(nextOff)
                    .with_size(ComponentSize{pixels(ask_action_w(app)), pixels(28)})
                    .with_custom_background(nextOff ? theme::ask_action_disabled_fill()
                                                    : theme::accent())
                    .with_border(nextOff ? ask_disabled_border() : theme::accent(),
                                 pixels(1.0f))
                    .with_custom_text_color(nextOff ? ask_disabled_ink()
                                                    : theme::window_bg())
                    .with_font_size(theme::type::SM)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_corner_radius(6.0f)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("ask_page_next"));
            ask_set_tab_stop(pageNext.ent(), !nextOff);
            if (askFocusPrimary_ && !nextOff) {
                ctx.set_focus(pageNext.ent().id);
                askFocusPrimary_ = false;
            }
            if (pageNext && !nextOff) {
                app.askState.pages[askId] = page + 1;
                cursor.clear();
                clicked = true;
                // The page this lands on is drawn next frame; the caret goes to
                // ITS primary button, so Return keeps walking the form instead
                // of falling out of a card whose focused row just went away.
                askFocusPrimary_ = true;
            }
        }
        if (!advancing) {
        auto submit = button(ctx, mk(actions.ent(), 1),
            ComponentConfig{}
                .with_label(submitOff ? std::string() : submitLabel)
                .with_disabled(submitOff)
                .with_on_draw_fg([submitOff, submitLabel](RectangleType r) {
                    if (submitOff)
                        draw_ask_action_label(r, submitLabel,
                                              ask_disabled_ink());
                })
                .with_size(ComponentSize{pixels(ask_action_w(app)),
                                         pixels(28)})
                .with_custom_background(
                    submitOff ? theme::ask_action_disabled_fill()
                              : theme::accent())
                .with_border(submitOff ? ask_disabled_border()
                                       : theme::accent(),
                             pixels(1.0f))
                .with_custom_text_color(submitOff ? ask_disabled_ink()
                                                  : theme::window_bg())
                .with_font_size(theme::type::SM)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(6.0f)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name("ask_submit"));
        ask_set_tab_stop(submit.ent(), !submitOff);
        if (askFocusPrimary_) {
            ctx.set_focus(submit.ent().id);
            askFocusPrimary_ = false;
        }
        if (submit && !submitOff && inputLive) {
            clicked = true;
            submit_ask(app, full, api::AskAction::Accept);
        }
        }

        const auto* allAsks =
            app.asks_for(app.pane().openSession->summary.id);
        if (allAsks != nullptr && allAsks->size() > 1) {
            auto next = button(ctx, mk(actions.ent(), 3),
                ComponentConfig{}
                    // "Next ask": a paged form's own Next is the primary
                    // button, and two buttons both saying Next would leave
                    // the reader guessing which one keeps their answers.
                    .with_label(tightRow ? "»" : "Next ask")
                    .with_size(ComponentSize{pixels(ask_action_w(app)),
                                             pixels(28)})
                    .with_margin(Margin{.left = pixels(kAskActionGap)})
                    .with_transparent_bg()
                    .with_border(theme::border_raised(), pixels(1.0f))
                    .with_custom_hover_bg(
                        theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(ask_enabled_action_ink())
                    .with_font_size(theme::type::SM)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_corner_radius(6.0f)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("ask_next"));
            if (next && inputLive) {
                const std::size_t at =
                    (open_ask_index(app) + 1) % allAsks->size();
                auto& leaving = app.askState.cursor_for(ask.id());
                leaving.question.clear();
                leaving.option.clear();
                app.askState.shownId = (*allAsks)[at].id();
                clicked = true;
            }
        }

        auto decline = button(ctx, mk(actions.ent(), 2),
            ComponentConfig{}
                .with_label((busy || !answerable || !inputLive || expired ||
                             tooShort)
                                ? std::string()
                                : declineLabel)
                .with_disabled(busy || !answerable || !inputLive ||
                               expired || tooShort)
                .with_on_draw_fg([off = (busy || !answerable || !inputLive ||
                                         expired || tooShort),
                                  declineLabel](RectangleType r) {
                    if (off)
                        draw_ask_action_label(r, declineLabel,
                                              ask_disabled_ink());
                })
                .with_size(ComponentSize{pixels(ask_action_w(app)),
                                         pixels(28)})
                .with_margin(Margin{.left = pixels(kAskActionGap)})
                .with_custom_background(
                    (busy || !answerable || !inputLive || expired || tooShort)
                        ? theme::ask_action_disabled_fill()
                        : theme::Color{0, 0, 0, 0})
                .with_border((busy || !answerable || !inputLive || expired ||
                              tooShort)
                                 ? ask_disabled_border()
                                 : theme::border_raised(),
                             pixels(1.0f))
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(
                    (busy || !answerable || !inputLive || expired)
                        ? ask_disabled_ink()
                        : ask_enabled_action_ink())
                .with_font_size(theme::type::SM)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(6.0f)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name("ask_decline"));
        ask_set_tab_stop(decline.ent(),
                         !(busy || !answerable || !inputLive || expired));
        if (decline && !busy && answerable && inputLive && !expired &&
            !tooShort) {
            clicked = true;
            submit_ask(app, full, api::AskAction::Decline);
        }

        app.askFocused = clicked || ctx.focus_in_subtree(card.ent().id);
        const bool actionFocused = ctx.focus_in_subtree(actions.ent().id);
        const bool widgetOwnsEnter = actionFocused;
        auto& cur = app.askState.cursor_for(ask.id());
        if (keysLive) {
            if (actionFocused) {
                cur.question.clear();
                cur.option.clear();
            }
            afterhours::EntityID focusedRow = 0;
            for (const AskRowId& row : askRowIds_)
                if (ctx.has_focus(row.id)) {
                    focusedRow = row.id;
                    cur.question = *row.question;
                    cur.option = *row.option;
                }
            if (focusedRow != askFocusedRow_) {
                if (focusedRow != 0)
                    scroll_ask_cursor_into_view(
                        body.ent(),
                        "ask_option_" + cur.question + "_" +
                            std::to_string(
                                hanabi::ask::option_index(ask, cur)));
                askFocusedRow_ = focusedRow;
            }
        }
        if (keysLive && app.escape == EscapeIntent::DeclineAsk && !busy &&
            answerable) {
            if (ask.kind == api::AskKind::Approval ||
                hanabi::ask::has_draft(ask, answer)) {
                app.askFocused = false;
                ctx.set_focus(ctx.ROOT);
            } else {
                submit_ask(app, full, api::AskAction::Cancel);
                app.askFocused = false;
                ctx.set_focus(ctx.ROOT);
            }
        }
        askEnterRow_ = 0;
        drive_ask_keyboard(ctx, app, ask, &body.ent(), widgetOwnsEnter,
                           keysLive);
    }

    // Staged files stay attached to one pane. The capability line below tells
    // the truth for adapters that can still send only the text.
    void render_attachments(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float gutter,
                            const api::OutgoingTarget& target,
                            const std::string& debugName) {
        auto& state = staged_state(target);
        auto& attachments = state.attachments;
        if (attachments.empty()) return;

        auto strip = div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(attachments_h(app, target))})
                // The gutter is carried per-row now that the composer bar has
                // none of its own (it gave it up so the hairline could span
                // the pane), so this block asks for the same inset the meter
                // row and the input row do.
                .with_padding(Padding{.right = pixels(gutter),
                                      .left = pixels(gutter)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(debugName));

        const float contentW = attachment_content_w(app);
        const std::size_t columns = attachment_columns(app, attachments.size());
        const std::size_t rows = (attachments.size() + columns - 1) / columns;
        const float chipW = contentW / static_cast<float>(columns) - 8.0f;
        auto chips = div(ctx, mk(strip.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(kAttachChipH *
                                                static_cast<float>(rows))})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::Wrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("composer_attach_chips"));

        int removeAt = -1;
        for (size_t i = 0; i < attachments.size(); ++i) {
            const auto& att = attachments[i];
            const std::string idx = std::to_string(i);

            auto chip = div(ctx, mk(chips.ent(), static_cast<int>(i) + 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(chipW), pixels(30)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.right = pixels(4), .left = pixels(4)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_border(theme::border(), pixels(1.0f))
                    .with_roundness(0.3f)
                    .with_debug_name("attach_chip_" + idx));

            // The thumbnail, drawn through the same decode cache the
            // transcript's inline images use. A path that will not decode
            // draws nothing rather than a broken box — the name beside it
            // still says which file this is.
            const std::string path = att.path;
            const bool image = att.is_image();
            auto thumb = button(ctx, mk(chip.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(22), pixels(22)})
                    .with_cursor(image ? afterhours::ui::CursorType::Pointer
                                       : afterhours::ui::CursorType::Default)
                    .with_margin(Margin{.right = pixels(6)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_bg([path, image](RectangleType r) {
                        if (image) {
                            hanabi::inline_image::draw(path, r.x, r.y, r.width,
                                                       r.height);
                            return;
                        }
                        const theme::Color ink = theme::text_secondary();
                        afterhours::draw_line_ex(
                            {r.x + 4.0f, r.y + 2.0f},
                            {r.x + 18.0f, r.y + 2.0f}, 1.0f, ink);
                        afterhours::draw_line_ex(
                            {r.x + 18.0f, r.y + 2.0f},
                            {r.x + 18.0f, r.y + 20.0f}, 1.0f, ink);
                        afterhours::draw_line_ex(
                            {r.x + 18.0f, r.y + 20.0f},
                            {r.x + 4.0f, r.y + 20.0f}, 1.0f, ink);
                        afterhours::draw_line_ex(
                            {r.x + 4.0f, r.y + 20.0f},
                            {r.x + 4.0f, r.y + 2.0f}, 1.0f, ink);
                        afterhours::draw_line_ex(
                            {r.x + 7.0f, r.y + 8.0f},
                            {r.x + 15.0f, r.y + 8.0f}, 1.0f, ink);
                        afterhours::draw_line_ex(
                            {r.x + 7.0f, r.y + 12.0f},
                            {r.x + 15.0f, r.y + 12.0f}, 1.0f, ink);
                    })
                    .with_debug_name("attach_thumb_" + idx));
            // Clicking a staged picture opens the markup sheet over it (the
            // reference's click-the-card-to-mark-up; Knots kt-cimg).
            if (thumb && image) app.open_markup(target, i, att.path);

            div(ctx, mk(chip.ent(), 2),
                ComponentConfig{}
                    .with_label(att.name)
                    .with_size(ComponentSize{pixels(std::max(24.0f, chipW - 56.0f)),
                                             pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("attach_name_" + idx));

            auto x = button(ctx, mk(chip.ent(), 3),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{
                        pixels(hanabi::control::kComfortableHitTarget),
                        pixels(hanabi::control::kComfortableHitTarget)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(theme::text_secondary())
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.3f)
                    .with_on_draw_fg(hanabi::icons::draw_fg(
                        "close", "\xc3\x97", theme::text_secondary(), 12.0f))
                    .with_debug_name("attach_remove_" + idx));
            if (x) removeAt = static_cast<int>(i);
        }

        const bool canAttach = app.client && app.client->supports_attachments();
        const std::string note = !state.attachmentNotice.empty()
                                     ? state.attachmentNotice
                                     : (canAttach
                                            ? "Ready to send · 5 files max"
                                            : "Text will send; files stay in the composer on this backend");
        div(ctx, mk(strip.ent(), 2),
            ComponentConfig{}
                .with_label(note)
                .with_size(ComponentSize{percent(1.0f), pixels(kAttachNoteH)})
                .with_margin(Margin{.top = pixels(rows > 1 ? 8.0f : 0.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::ask_caveat_ink())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("composer_attach_note"));

        if (removeAt >= 0) {
            api::disk_cache::remove_retained_attachment(
                attachments[static_cast<std::size_t>(removeAt)]);
            attachments.erase(attachments.begin() + removeAt);
            state.attachmentNotice.clear();
            const bool reply = app.view == SmartView::Chat &&
                               app.pane().openSession;
            const std::string id = reply
                                       ? app.pane().openSession->summary.id
                                       : std::string("__kickoff__");
            api::disk_cache::save_draft_state(
                model::persisted_reply_key(app.focusedPane, id),
                api::disk_cache::Draft{state.replyDraft, attachments});
            state.persistedAttachments = attachments;
        }
    }
    static const char* goal_phase_label(api::GoalPhase phase) {
        switch (phase) {
            case api::GoalPhase::Active: return "ACTIVE";
            case api::GoalPhase::Paused: return "PAUSED";
            case api::GoalPhase::Blocked: return "BLOCKED";
            case api::GoalPhase::Completed: return "COMPLETED";
            case api::GoalPhase::Cleared: return "CLEARED";
            case api::GoalPhase::Unknown: return "UPDATED";
        }
        return "UPDATED";
    }

    static const char* plan_status_label(api::SessionPlanStep::Status status) {
        switch (status) {
            case api::SessionPlanStep::Status::Completed: return "complete";
            case api::SessionPlanStep::Status::InProgress: return "in progress";
            case api::SessionPlanStep::Status::Pending: return "pending";
            case api::SessionPlanStep::Status::Cancelled: return "cancelled";
            case api::SessionPlanStep::Status::Unknown: return "unknown";
        }
        return "unknown";
    }

    static theme::Color plan_status_color(api::SessionPlanStep::Status status) {
        switch (status) {
            case api::SessionPlanStep::Status::Completed:
                return theme::status_review();
            case api::SessionPlanStep::Status::InProgress:
                return theme::accent();
            case api::SessionPlanStep::Status::Pending:
                return theme::text_secondary();
            case api::SessionPlanStep::Status::Cancelled:
            case api::SessionPlanStep::Status::Unknown:
                return theme::text_faint();
        }
        return theme::text_faint();
    }

    static void draw_plan_status(RectangleType r,
                                 api::SessionPlanStep::Status status) {
        const float cx = r.x + 13.0f;
        const float cy = r.y + r.height * 0.5f;
        const theme::Color color = plan_status_color(status);
        switch (status) {
            case api::SessionPlanStep::Status::Completed:
                afterhours::draw_line_ex(afterhours::vec2{cx - 4.0f, cy},
                                         afterhours::vec2{cx - 1.0f, cy + 3.0f},
                                         1.6f, color);
                afterhours::draw_line_ex(afterhours::vec2{cx - 1.0f, cy + 3.0f},
                                         afterhours::vec2{cx + 5.0f, cy - 4.0f},
                                         1.6f, color);
                break;
            case api::SessionPlanStep::Status::InProgress:
                afterhours::draw_triangle(
                    afterhours::vec2{cx - 3.0f, cy - 5.0f},
                    afterhours::vec2{cx - 3.0f, cy + 5.0f},
                    afterhours::vec2{cx + 5.0f, cy}, color);
                break;
            case api::SessionPlanStep::Status::Pending:
                afterhours::draw_ring_segment(cx, cy, 3.0f, 4.0f, 0.0f,
                                              360.0f, 20, color);
                break;
            case api::SessionPlanStep::Status::Cancelled:
                afterhours::draw_line_ex(afterhours::vec2{cx - 4.0f, cy - 4.0f},
                                         afterhours::vec2{cx + 4.0f, cy + 4.0f},
                                         1.4f, color);
                afterhours::draw_line_ex(afterhours::vec2{cx + 4.0f, cy - 4.0f},
                                         afterhours::vec2{cx - 4.0f, cy + 4.0f},
                                         1.4f, color);
                break;
            case api::SessionPlanStep::Status::Unknown:
                afterhours::draw_ring_segment(cx, cy, 0.0f, 2.0f, 0.0f,
                                              360.0f, 16, color);
                break;
        }
    }

    // The context meter's popover, the reference's ContextPopover in the two
    // states Appearance's "Full context detail" gives it. Header "Context"
    // and the fill line (how full the window is, and whether the count is
    // stale). OFF: a "Details" disclosure row, closed for each showing;
    // opened, it draws the ledger. ON: the ledger is drawn outright. The
    // ledger is what the attach reported (hello.state.tokens, spec 081),
    // each row only when its number was reported: Conversation (lifetime in
    // / out), the cache split, the last call, the last compaction, the
    // sub-agent rollup, and the reference's closing sentence. No "Compact
    // now": hanabi's client has no compaction verb, so the button would be
    // a fake control -- it stays open (api-parity.md).
    // "Compact now" (the reference's compactButton + compactStatusLine).
    // The state is the FOLDS': queued = the attach's pending slot or the
    // stream's compact_requested; running = the compacting signal; offline =
    // no live subscription; the gesture's own receipt (sent / refused /
    // unconfirmed) shows beneath while no fold has answered it. The button
    // is enabled only when available; a backend without the verb keeps the
    // button, disabled, and says why -- nothing is sent.
    enum class CompactState { Available, Sending, Queued, Running, Offline, Unsupported, ReadOnly };
    static CompactState compact_state(const AppComponent& app, const Pane& pane) {
        if (!app.client || !app.client->supports_compact()) return CompactState::Unsupported;
        // The reference's first test: a viewer without write access sees no
        // button at all ("Only this session's owner can compact it.").
        // Unknown access is NOT read-only -- the server enforces the write.
        if (pane.openSession && api::access_is_read_only(pane.openSession->access))
            return CompactState::ReadOnly;
        const bool streamingThis = app.transfer && app.streamPendingSession == pane.selectedId;
        if (streamingThis && app.transfer->compacting.load()) return CompactState::Running;
        if (pane.openSession && pane.openSession->pending_compaction) return CompactState::Queued;
        if (streamingThis && app.transfer->compactQueued.load()) return CompactState::Queued;
        if (app.compactionInFlight && app.compactionInFlight->sessionId == pane.selectedId)
            return CompactState::Sending;  // in flight: not pressable twice, and not queued
        // The reference's `.offline` is "the session's connection is not
        // live". hanabi holds no standing socket per session -- every verb
        // opens its own attach (rename, options, compact alike) -- so the
        // fact it CAN know is whether the last attach to this session was
        // refused (an attach refusal on record); `liveSubs` is the http
        // backend's SSE fan-in, absent on agentcloud and the mock alike,
        // and read as "offline" it disabled the button everywhere (measured
        // in the debug slot: "Not connected" on the mock).
        if (app.attachRefusals.count(pane.selectedId) != 0) return CompactState::Offline;
        return CompactState::Available;
    }

    void render_context_popover(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, Entity& anchorEnt, const Pane& ownPane,
                                const api::ContextUsage& usage, int64_t tok,
                                int64_t budget, bool counted) {
        if (!app.contextPopoverOpen && !contextPopoverWasOpen_) return;
        auto popRoot = mk(parent, 3500);
        RectangleType anchor = anchorEnt.get<afterhours::ui::UIComponent>().rect();
        anchor.y -= 24.0f;
        if (!app.contextPopoverOpen) {
            afterhours::ui::imm::popover(ctx, popRoot, anchor, app.contextPopoverOpen,
                                         afterhours::ui::overlay::Placement::Above);
            contextPopoverWasOpen_ = false;
            return;
        }
        // imm::popover puts focus on its panel at the open (menu.h :347) and
        // stays open while focus is inside the subtree. MEASURED (probe on
        // 613e2da): setting focus onto a child created THIS frame at the open
        // edge drops focus to ROOT at the end of the frame (the child is not
        // yet in focused_ids), and the next frame's dismiss rule closes the
        // panel before its body runs -- the popover never renders. So no
        // focus grab at the open edge; the library's own grab is the one.
        contextPopoverWasOpen_ = true;

        const bool detailSetting = Settings::get().get_context_detail();
        const bool ledgerOpen = detailSetting || app.contextDetailsExpanded;
        const bool hasConversation = usage.has_lifetime();
        const bool hasCache = usage.cache_read_durable >= 0 || usage.cache_creation_durable >= 0;
        const bool hasLastCall = usage.last_call_input >= 0;
        const bool hasCompaction = usage.last_compaction_before >= 0;
        const bool hasChildren = usage.children_input >= 0 || usage.children_output >= 0;
        const bool ledgerBuilt =
            hasConversation || hasCache || hasLastCall || hasCompaction || hasChildren;

        constexpr float kPopW = 300.0f;
        constexpr float kInset = 12.0f;
        constexpr float kHeadH = 22.0f;
        constexpr float kLineH = 18.0f;
        constexpr float kRuleH = 9.0f;
        const float innerW = kPopW - kInset * 2.0f;
        const std::string sessionId = ownPane.selectedId;
        const CompactState compactState = compact_state(app, ownPane);
        const auto* gesture = app.compaction_gesture(sessionId);
        std::string statusText;
        switch (compactState) {
            case CompactState::Available: break;
            case CompactState::Sending: statusText = "Sending\xe2\x80\xa6"; break;
            case CompactState::Queued:
                statusText = "Compaction queued. It lands at the next tool boundary.";
                break;
            case CompactState::Running: statusText = "Compacting now."; break;
            case CompactState::Offline:
                statusText = "Not connected. Reconnect to compact.";  // the attach was refused
                break;
            case CompactState::Unsupported:
                statusText = "This backend cannot compact a conversation.";
                break;
            case CompactState::ReadOnly:
                statusText = "Only this session's owner can compact it.";
                break;
        }
        // The gesture's own receipt while no fold has answered it: a send
        // that returned proves SENT; a refusal is the server's words; a
        // closed socket or deadline is unknown, never "refused" or "done".
        if (gesture && compactState != CompactState::Queued &&
            compactState != CompactState::Running && compactState != CompactState::Sending) {
            switch (gesture->outcome) {
                case AppComponent::CompactionOutcome::Sending:
                    break;
                case AppComponent::CompactionOutcome::Sent:
                    statusText = "Sent. Waiting for the server to queue it.";
                    break;
                case AppComponent::CompactionOutcome::Refused:
                    statusText = "Refused: " + gesture->text;
                    break;
                case AppComponent::CompactionOutcome::Unconfirmed:
                    statusText = "Sent, but not confirmed: " + gesture->text;
                    break;
                case AppComponent::CompactionOutcome::Unsupported:
                case AppComponent::CompactionOutcome::None:
                    break;
            }
        }
        // The button is OFFERED unless read-only (the reference's
        // compactOffered), enabled only when available.
        const bool compactOffered = compactState != CompactState::ReadOnly;
        int lines = 1;  // the fill line
        if (compactOffered) lines += 1;  // the Compact now row
        if (!statusText.empty()) lines += 1;
        if (!detailSetting) lines += 1;  // the Details row
        int rules = 0;
        if (ledgerOpen && ledgerBuilt) {
            if (hasConversation) { lines += 1; rules += 1; }
            if (hasCache) lines += 1;
            if (hasLastCall) lines += 1;
            if (hasCompaction) { lines += 1; rules += 1; }
            if (hasChildren) { lines += 1; rules += 1; }
            lines += 1; rules += 1;  // the closing sentence
        } else if (ledgerOpen && !ledgerBuilt) {
            lines += 1;
        }
        const float popH = kInset + kHeadH + kLineH * static_cast<float>(lines) +
                           kRuleH * static_cast<float>(rules) + kInset;

        const auto previousSurface = ctx.theme.surface;
        ctx.theme.surface = theme::panel_bg_2();
        auto pop = afterhours::ui::imm::popover(
            ctx, popRoot, anchor, app.contextPopoverOpen,
            afterhours::ui::overlay::Placement::Above,
            hanabi::surface::menu(kPopW, popH, 7)
                .with_padding(Padding{})
                .with_debug_name("context_popover"));
        ctx.theme.surface = previousSurface;
        if (!pop) return;
        publish_popover_occluder(pop.ent());
        // MEASURED (dump_focusable on 47814a0): every DIRECT child of the
        // panel -- the Details row, the compact button, even the plain status
        // label -- carried SkipWhenTabbing, re-added each frame. imm::popover
        // builds its panel as a tray() (menu.h :332), and HandleTrayNavigation
        // tags every child of a HasTray entity so the tray's own Up/Down
        // owns them; a tagged child never enters the focus set, so focus_ui /
        // Tab / a press's focus all dropped. The model panel's rows work
        // because they sit one level down, inside a column. Same shape here:
        // one column under the panel, every line a child of the column. (It
        // also carries the insets the panel drops -- gap #600's cousin.)
        auto column = div(ctx, mk(pop.ent(), 899),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(kInset), .right = pixels(kInset),
                                      .bottom = pixels(kInset), .left = pixels(kInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_debug_name("context_popover_column"));
        Entity& col = column.ent();

        int key = 900;
        const auto line = [&](const std::string& text, theme::Color color, float h,
                              float fontSize, const std::string& name, bool emphasis = false) {
            auto cfg = ComponentConfig{}
                           .with_label(text)
                           .with_size(ComponentSize{pixels(innerW), pixels(h)})
                           .with_transparent_bg()
                           .with_custom_text_color(color)
                           .with_font_size(fontSize)
                           .with_alignment(TextAlignment::Left)
                           .with_debug_name(name);
            if (emphasis) cfg.with_font_weight(theme::type::EMPHASIS);
            return div(ctx, mk(col, key++), cfg);
        };
        const auto rule = [&](const char* name) {
            div(ctx, mk(col, key++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(innerW), pixels(kRuleH)})
                    .with_transparent_bg()
                    .with_on_draw_fg([](RectangleType r) {
                        afterhours::draw_rectangle(
                            RectangleType{r.x, std::round(r.y + 4.0f), r.width, 1.0f},
                            theme::border());
                    })
                    .with_debug_name(name));
        };
        const auto n = [](int64_t v) { return fmtutil::compact_count(std::max<int64_t>(0, v)); };
        const auto in_out = [&](int64_t in, int64_t out) {
            return n(in) + " in \xc2\xb7 " + n(out) + " out";
        };

        auto head = line("Context", theme::text_primary(), kHeadH, theme::type::SM,
                         "context_popover_title", /*emphasis=*/true);
        hanabi::a11y::set_name(head.ent(), "Context", hanabi::a11y::Role::Menu);
        // The title anchors focus when there is no Details row to hold it.
        head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](afterhours::Entity&) {});
        head.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
        head.ent().addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();

        std::string fill = counted ? n(tok) : "~" + n(tok);
        if (budget > 0) {
            const int pct = static_cast<int>(std::lround(
                100.0 * static_cast<double>(tok) / static_cast<double>(budget)));
            fill += " of " + n(budget) + " tokens \xc2\xb7 " + std::to_string(pct) + "% full";
        } else {
            fill += " tokens";
        }
        if (usage.stale) fill += " \xc2\xb7 stale";
        line(fill, theme::text_secondary(), kLineH, theme::type::SM, "context_popover_fill");

        // ── Compact now: a stroke capsule, accent when pressable ──
        if (compactOffered) {
            const bool enabled = compactState == CompactState::Available;
            const std::string word = "Compact now";
            const float textW = std::ceil(theme::text_px(word.c_str(), theme::type::NANO));
            const float w = textW + 14.0f;
            auto actions = div(ctx, mk(col, key++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(innerW), pixels(kLineH)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg()
                    .with_debug_name("context_popover_actions"));
            auto btn = button(ctx, mk(actions.ent(), 1),
                ComponentConfig{}
                    .with_label(word)
                    .with_size(ComponentSize{pixels(w), pixels(kLineH - 2.0f)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(enabled ? theme::hover_over(theme::panel_bg_2())
                                                  : theme::panel_bg_2())
                    .with_custom_text_color(enabled ? theme::accent() : theme::text_secondary())
                    .with_font_size(theme::type::NANO)
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(1.0f)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_on_draw_fg([enabled](RectangleType r) {
                        theme::Color stroke = enabled ? theme::accent() : theme::border();
                        if (enabled) stroke.a = static_cast<unsigned char>(255 * 0.55f);
                        afterhours::draw_rectangle_rounded_lines(
                            RectangleType{r.x, r.y, r.width, r.height}, 1.0f, 12, stroke,
                            std::bitset<4>().set());
                    })
                    .with_debug_name("context_compact_now"));
            hanabi::a11y::describe(btn.ent(), {.value = "Compact now",
                                               .role = hanabi::a11y::Role::Button,
                                               .enabled = enabled});
            if (!enabled) {
                // Disabled: no listener (a press is a press on the panel; the
                // screen reader is refused), no place in the focus walk.
                btn.ent().removeComponentIfExists<afterhours::ui::HasClickListener>();
            } else {
                btn.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
                btn.ent().removeComponentIfExists<afterhours::ui::SkipWhenTabbing>();
                const int paneAt = pane_index(app, ownPane);
                hanabi::ui::act_on_press(btn, [&app, sessionId, paneAt, &ctx,
                                               panelId = pop.ent().id] {
                    if (sessionId.empty()) return;
                    // ONE key per gesture: a retry of a gesture the server may
                    // have seen reuses its key; a fresh gesture (no receipt
                    // outstanding) mints one. Never a new key for an unknown
                    // outcome.
                    api::CompactionRequest req;
                    if (const auto* g = app.compaction_gesture(sessionId);
                        g != nullptr && !g->last.idempotency_key.empty())
                        req = g->last;
                    else
                        req.idempotency_key = api::attachments::make_local_id();
                    app.requestCompaction =
                        AppComponent::CompactionAsk{sessionId, paneAt, req};
                    // Focus onto the PANEL holds; onto the pressed button it
                    // drops in-frame and the panel dismisses (measured on the
                    // Details row; the full-suite run showed the same on this
                    // button: found at :20, gone at :23).
                    ctx.set_focus(panelId);
                });
            }
        }
        if (!statusText.empty())
            line(statusText,
                 gesture && (gesture->outcome == AppComponent::CompactionOutcome::Refused ||
                             gesture->outcome == AppComponent::CompactionOutcome::Unconfirmed) &&
                         compactState != CompactState::Queued &&
                         compactState != CompactState::Running
                     ? theme::status_review()
                     : theme::text_faint(),
                 kLineH, theme::type::MICRO, "context_compact_status");

        if (!detailSetting) {
            auto row = button(ctx, mk(col, key++),
                ComponentConfig{}
                    .with_label(std::string(app.contextDetailsExpanded ? "\xe2\x8c\x84 " : "\xe2\x80\xba ") +
                                "Details")
                    .with_size(ComponentSize{pixels(innerW), pixels(kLineH)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("context_popover_details"));
            hanabi::a11y::describe(row.ent(), {.value = "Details",
                                               .role = hanabi::a11y::Role::Button,
                                               .expanded = app.contextDetailsExpanded});
            row.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
            // MEASURED (dump_focusable on 57044e4): this row carried
            // SkipWhenTabbing -- HandleTabbing never admitted it to the focus
            // set, so every focus set on it (focus_ui, Tab, the press) was
            // dropped at the frame's end. The tag is sticky on an entity imm
            // re-uses (addComponentIfMissing, never removed), and this row's
            // key was 1 under a panel rebuilt on every size change; the row
            // now takes a fresh key like every other line and sheds the tag
            // explicitly each frame. Only the title is skipped.
            row.ent().removeComponentIfExists<afterhours::ui::SkipWhenTabbing>();
            hanabi::ui::act_on_press(row, [&app, panelId = pop.ent().id, &ctx] {
                app.contextDetailsExpanded = !app.contextDetailsExpanded;
                // MEASURED (dump_last_press on the press frame): the press
                // dispatches -- hot, active and `down` all name this row --
                // but focus set onto the ROW drops to ROOT by the end of the
                // frame and the next frame's dismiss rule closes the panel.
                // Focus onto the PANEL is what the library's own open does
                // (menu.h :347) and it holds; the panel then stays.
                ctx.set_focus(panelId);
            });
        }

        if (ledgerOpen && ledgerBuilt) {
            if (hasConversation) {
                rule("context_popover_rule_a");
                line("Conversation  " + in_out(usage.input_durable, usage.output_durable),
                     theme::text_primary(), kLineH, theme::type::SM, "context_conversation");
            }
            if (hasCache)
                line("Cache  " + n(usage.cache_read_durable) + " read \xc2\xb7 " +
                         n(usage.cache_creation_durable) + " written",
                     theme::text_secondary(), kLineH, theme::type::SM, "context_cache");
            if (hasLastCall)
                line("Last call  " + in_out(usage.last_call_input, usage.last_call_output),
                     theme::text_secondary(), kLineH, theme::type::SM, "context_last_call");
            if (hasCompaction) {
                rule("context_popover_rule_b");
                line("Last compaction  ~" + n(usage.last_compaction_before) + " \xe2\x86\x92 ~" +
                         n(usage.last_compaction_after),
                     theme::text_secondary(), kLineH, theme::type::SM, "context_compaction");
            }
            if (hasChildren) {
                rule("context_popover_rule_c");
                line("Sub-agents  " + in_out(usage.children_input, usage.children_output),
                     theme::text_secondary(), kLineH, theme::type::SM, "context_subagents");
            }
            rule("context_popover_rule_d");
            line("Durable counts survive restarts; older turns compact automatically as the "
                 "session grows.",
                 theme::text_faint(), kLineH, theme::type::MICRO, "context_popover_note");
        } else if (ledgerOpen && !ledgerBuilt) {
            line("The server reported no ledger for this conversation.", theme::text_faint(),
                 kLineH, theme::type::MICRO, "context_popover_empty");
        }
    }

    // The files this session changed, re-folded only when an edit/write row
    // changed: the signature walks the rows (no allocation) and the parse runs
    // when it moves.
    const std::vector<api::changes::File>& changes_for(const api::Session& session) {
        std::size_t sig = session.messages.size();
        for (std::size_t i = 0; i < session.messages.size(); ++i) {
            const api::Message& m = session.messages[i];
            if (m.tool_input.empty()) continue;
            sig = sig * 1000003u + i * 31u + m.tool_input.size() * 7u +
                  m.tool_status.size();
        }
        if (changesMemo_.sessionId != session.summary.id ||
            changesMemo_.signature != sig) {
            std::vector<api::changes::Call> calls;
            for (const api::Message& m : session.messages) {
                if (m.tool_input.empty()) continue;
                calls.push_back({m.subtitle, m.tool_input, m.tool_status == "completed",
                                 m.tool_node});
            }
            changesMemo_.files = api::changes::fold(calls);
            changesMemo_.sessionId = session.summary.id;
            changesMemo_.signature = sig;
        }
        return changesMemo_.files;
    }

    // The files-changed panel: the list (name, folder, +adds -dels), and one
    // file's edits as diffs with context -- or its whole text, when the last
    // write and every later edit place exactly.
    void render_changes_popover(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, Entity& anchorEnt,
                                const std::vector<api::changes::File>& files) {
        if (files.empty()) app.changesPopoverOpen = false;
        if (!app.changesPopoverOpen && app.changesStayOpen && !files.empty()) {
            app.changesStayOpen = false;
            app.changesPopoverOpen = true;
        }
        if (!app.changesPopoverOpen && !changesPopoverWasOpen_) return;
        auto popRoot = mk(parent, 3450);
        RectangleType anchor = anchorEnt.get<afterhours::ui::UIComponent>().rect();
        anchor.y -= 24.0f;
        if (!app.changesPopoverOpen) {
            if (std::getenv("HANABI_DUMP")) {
                const auto name_of = [](afterhours::EntityID id) {
                    auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
                    return opt.valid() && opt.asE().has<afterhours::ui::UIComponentDebug>()
                               ? opt.asE().get<afterhours::ui::UIComponentDebug>().name()
                               : std::string("?");
                };
                std::fprintf(stderr,
                             "changes popover closing: focus=%s hot=%s prev_hot=%s pressed=%d "
                             "released=%d stay=%d fileKey=%s\n",
                             name_of(ctx.focus_id).c_str(), name_of(ctx.hot_id).c_str(),
                             name_of(ctx.prev_hot_id).c_str(), ctx.mouse.just_pressed ? 1 : 0,
                             ctx.mouse.just_released ? 1 : 0, app.changesStayOpen ? 1 : 0,
                             app.changesFileKey.c_str());
            }
            afterhours::ui::imm::popover(ctx, popRoot, anchor, app.changesPopoverOpen,
                                         afterhours::ui::overlay::Placement::Above);
            changesPopoverWasOpen_ = false;
            app.changesFileKey.clear();
            app.changesShowWhole = false;
            app.changesStayOpen = false;
            return;
        }
        changesPopoverWasOpen_ = true;

        const api::changes::File* file = nullptr;
        for (const auto& f : files)
            if (f.key == app.changesFileKey) file = &f;
        if (file == nullptr) app.changesFileKey.clear();

        constexpr float kPopW = 520.0f;
        constexpr float kRowH = 26.0f;
        constexpr float kLineH = 17.0f;
        constexpr int kMaxLines = 24;
        // What the file view draws, flattened: a header per edit when there
        // are several, then its lines -- or the whole text.
        struct Shown {
            api::changes::Side side;
            std::string text;
            bool header = false;
        };
        std::vector<Shown> shown;
        std::string whole;
        const bool wholeKnown = file != nullptr && api::changes::whole_text(*file, &whole);
        if (file != nullptr) {
            if (app.changesShowWhole && wholeKnown) {
                for (auto& l : api::changes::split_lines(whole))
                    shown.push_back({api::changes::Side::Context, std::move(l)});
            } else {
                for (std::size_t k = 0; k < file->edits.size(); ++k) {
                    if (file->edits.size() > 1)
                        shown.push_back({api::changes::Side::Context,
                                         "edit " + std::to_string(k + 1) + " of " +
                                             std::to_string(file->edits.size()),
                                         true});
                    for (auto& l : api::changes::diff_lines(file->edits[k].oldText,
                                                            file->edits[k].newText))
                        shown.push_back({l.side, std::move(l.text)});
                }
            }
        }
        const int drawnLines = std::min<int>(kMaxLines, static_cast<int>(shown.size()));
        const bool clipped = static_cast<int>(shown.size()) > drawnLines;
        float popH = 16.0f + 28.0f;
        if (file == nullptr) {
            popH += kRowH * static_cast<float>(files.size());
            if (Settings::get().get_changed_file_rows()) {
                std::optional<hanabi::changed_files::Group> last;
                for (const auto& r : hanabi::changed_files::rows(files)) {
                    if (!last || *last != r.group) popH += 20.0f;
                    last = r.group;
                }
            }
        } else
            popH += 26.0f + kLineH * static_cast<float>(drawnLines) + (clipped ? 18.0f : 0.0f);

        const auto previousSurface = ctx.theme.surface;
        ctx.theme.surface = theme::panel_bg_2();
        auto pop = afterhours::ui::imm::popover(
            ctx, popRoot, anchor, app.changesPopoverOpen,
            afterhours::ui::overlay::Placement::Above,
            hanabi::surface::menu(kPopW, popH, 7)
                .with_padding(Padding{.top = pixels(8), .right = pixels(10),
                                      .bottom = pixels(8), .left = pixels(10)})
                .with_debug_name("changes_popover"));
        ctx.theme.surface = previousSurface;
        if (!pop) {
            // Dismissed by a press that was a step inside the panel: reopen.
            if (app.changesStayOpen) {
                app.changesStayOpen = false;
                app.changesPopoverOpen = true;
            }
            return;
        }
        publish_popover_occluder(pop.ent());

        const auto sum = api::changes::summary(files);
        const auto text_row = [&](int key, const std::string& label, float h,
                                  theme::Color ink, const std::string& dbg,
                                  float size = theme::type::SM) {
            div(ctx, mk(pop.ent(), key),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{percent(1.0f), pixels(h)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(size)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg));
        };
        if (file == nullptr && Settings::get().get_changed_file_rows()) {
            text_row(1, api::changes::header_label(sum) + "   " +
                            api::changes::counts(sum.additions, sum.deletions),
                     28.0f, theme::text_primary(), "changes_header", theme::type::CHROME_BODY);
            const auto rows = hanabi::changed_files::rows(files);
            std::optional<hanabi::changed_files::Group> lastGroup;
            int key = 20;
            for (const auto& r : rows) {
                const auto& f = files[r.index];
                if (!lastGroup || *lastGroup != r.group) {
                    lastGroup = r.group;
                    text_row(key++, std::string(hanabi::changed_files::group_label(r.group)),
                             20.0f, theme::text_faint(),
                             "changes_group_" + hanabi::changed_files::lower(
                                                    hanabi::changed_files::group_label(r.group)),
                             theme::type::MICRO);
                }
                auto row = button(ctx, mk(pop.ent(), key++),
                    hanabi::surface::option_row(kPopW - 20.0f, kRowH, false, 8)
                        .with_label("")
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_debug_name("changes_file_" + std::to_string(r.index)));
                const bool added = r.mark == hanabi::changed_files::Mark::Written;
                auto markTile = button(ctx, mk(row.ent(), 1),
                    ComponentConfig{}
                        .with_label(std::string(1, hanabi::changed_files::letter(r.mark)))
                        .with_size(ComponentSize{pixels(18), pixels(18)})
                        .with_margin(Margin{.right = pixels(8), .left = pixels(4)})
                        .with_custom_background(added ? theme::status_review()
                                                      : theme::status_active())
                        .with_custom_text_color(theme::window_bg())
                        .with_font("mono", theme::type::MICRO)
                        .with_alignment(TextAlignment::Center)
                        .with_roundness(0.3f)
                        .with_render_layer(8)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_debug_name(added ? "changes_mark_written" : "changes_mark_modified"));
                hanabi::ui::act_on_press(markTile, [&app, key = f.key] {
                    app.changesFileKey = key;
                    app.changesShowWhole = false;
                    app.changesStayOpen = true;
                });
                div(ctx, mk(row.ent(), 2),
                    ComponentConfig{}
                        .with_label(r.shown + (f.node.empty() ? std::string() : "   \xc2\xb7 " + f.node))
                        .with_size(ComponentSize{pixels(kPopW - 20.0f - 30.0f - 90.0f), pixels(18)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f)
                        .with_render_layer(8)
                        .with_debug_name("changes_path_" + std::to_string(r.index)));
                div(ctx, mk(row.ent(), 3),
                    ComponentConfig{}
                        .with_label(api::changes::counts(f.additions(), f.deletions()))
                        .with_size(ComponentSize{pixels(80), pixels(18)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font("mono", theme::type::MICRO)
                        .with_alignment(TextAlignment::Right)
                        .with_roundness(0.0f)
                        .with_render_layer(8)
                        .with_debug_name("changes_counts_" + std::to_string(r.index)));
                hanabi::ui::act_on_press(row, [&app, key = f.key] {
                    app.changesFileKey = key;
                    app.changesShowWhole = false;
                    app.changesStayOpen = true;
                });
            }
            return;
        }
        if (file == nullptr) {
            text_row(1, api::changes::header_label(sum) + "   " +
                            api::changes::counts(sum.additions, sum.deletions),
                     28.0f, theme::text_primary(), "changes_header", theme::type::CHROME_BODY);
            for (std::size_t i = 0; i < files.size(); ++i) {
                const auto& f = files[i];
                std::string label = f.name();
                if (!f.directory().empty()) label += "   " + f.directory();
                if (!f.node.empty()) label += "   \xc2\xb7 " + f.node;
                label += "   " + api::changes::counts(f.additions(), f.deletions());
                auto row = button(ctx, mk(pop.ent(), 20 + static_cast<int>(i)),
                    hanabi::surface::option_row(kPopW - 20.0f, kRowH, false, 8)
                        .with_label(label)
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("changes_file_" + std::to_string(i)));
                // Acted on in the listener: a popover row's `if (row)` is
                // read after the popover has already dismissed itself
                // (act_on_press.h, afterhours_gaps #599).
                hanabi::ui::act_on_press(row, [&app, key = f.key] {
                    app.changesFileKey = key;
                    app.changesShowWhole = false;
                    app.changesStayOpen = true;
                });
            }
            return;
        }
        auto bar = div(ctx, mk(pop.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(28)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_debug_name("changes_file_bar"));
        auto back = button(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_label("\xe2\x80\xb9 Files")
                .with_size(ComponentSize{pixels(70), pixels(24)})
                .with_transparent_bg()
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("changes_back"));
        hanabi::ui::act_on_press(back, [&app] {
            app.changesFileKey.clear();
            app.changesShowWhole = false;
            app.changesStayOpen = true;
        });
        div(ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_label(file->path + "   " +
                            api::changes::counts(file->additions(), file->deletions()))
                .with_size(ComponentSize{pixels(kPopW - 20.0f - 70.0f - (wholeKnown ? 110.0f : 0.0f)),
                                         pixels(24)})
                .with_margin(Margin{.left = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("changes_file_path"));
        if (wholeKnown) {
            auto toggle = button(ctx, mk(bar.ent(), 3),
                ComponentConfig{}
                    .with_label(app.changesShowWhole ? "Changes" : "Whole file")
                    .with_size(ComponentSize{pixels(100), pixels(24)})
                    .with_transparent_bg()
                    .with_border(theme::border_raised(), pixels(1.0f))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_corner_radius(6.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name("changes_whole_toggle"));
            hanabi::ui::act_on_press(toggle, [&app] {
                app.changesShowWhole = !app.changesShowWhole;
                app.changesStayOpen = true;
            });
        }
        for (int i = 0; i < drawnLines; ++i) {
            const Shown& l = shown[static_cast<std::size_t>(i)];
            const char* sign = l.header ? "" :
                (l.side == api::changes::Side::Added ? "+ " :
                 (l.side == api::changes::Side::Removed ? "\xe2\x88\x92 " : "  "));
            const theme::Color ink =
                l.header ? theme::text_secondary()
                         : (l.side == api::changes::Side::Added ? theme::status_review()
                            : (l.side == api::changes::Side::Removed ? theme::status_blocked()
                                                                     : theme::text_primary()));
            // A files-changed line is selectable like a prose line
            // (kt-pgws, the reference's quote-code-into-chat): drag-select a diff/whole-file line here and the
            // composer chip quotes it into the draft. The fill is
            // transparent, so the band paints in on_draw_bg behind the
            // glyphs exactly as on a transcript line.
            const std::string shownLine =
                std::string(sign) + (l.text.empty() ? " " : l.text);
            const auto lep = mk(pop.ent(), 100 + i);
            Entity& lineEnt = lep.first.get();
            auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
            ld.text = shownLine;
            ld.query.clear();
            ld.findOffsets.clear();
            ld.links.clear();
            ld.id = lineEnt.id;
            ecs::LineDrawState* ldp = &ld;
            auto lineEl = div(ctx, lep,
                ComponentConfig{}
                    .with_label(shownLine)
                    .with_size(ComponentSize{percent(1.0f), pixels(kLineH)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_on_draw_bg([ldp](RectangleType r) {
                        hanabi::text_select::draw(ldp->id, r, ldp->text,
                                                  theme::type::SM);
                    })
                    .with_debug_name("changes_line_" + std::to_string(i)));
            selectable_text(ctx, lineEl.ent(), shownLine, theme::type::SM);
        }
        if (clipped)
            text_row(99, std::to_string(shown.size() - static_cast<std::size_t>(drawnLines)) +
                             " more lines",
                     18.0f, theme::text_secondary(), "changes_more");
    }

    void render_drafts_menu(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                            float absX, float absY, float inputW, float gutter) {
        auto& sd = app.serverDrafts;
        if (!sd.open) return;
        constexpr float kRowH = hanabi::surface::kMenuRowH;
        const std::size_t shown = std::min<std::size_t>(sd.rows.size(), 8);
        const float bodyH = sd.rows.empty() ? kRowH : kRowH * static_cast<float>(shown);
        const float moreH = sd.rows.size() > shown ? 20.0f : 0.0f;
        const float menuH = 26.0f + bodyH + moreH + 8.0f;
        auto menuConfig = hanabi::surface::menu(inputW, menuH, 7);
        menuConfig.with_absolute_position()
            .with_translate(absX + gutter, absY - menuH - 6.0f)
            .with_debug_name("drafts_popover");
        auto menu = div(ctx, mk(parent, 3150), menuConfig);
        div(ctx, mk(menu.ent(), 1),
            ComponentConfig{}
                .with_label("SAVED DRAFTS")
                .with_size(ComponentSize{percent(1.0f), pixels(26)})
                .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("drafts_popover_title"));
        if (sd.rows.empty()) {
            div(ctx, mk(menu.ent(), 2),
                ComponentConfig{}
                    .with_label(sd.pending ? "Loading your saved drafts\xe2\x80\xa6" : sd.note)
                    .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                    .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("drafts_popover_note"));
            return;
        }
        for (std::size_t i = 0; i < shown; ++i) {
            const api::drafts::ServerDraft& d = sd.rows[i];
            auto row = button(ctx, mk(menu.ent(), 10 + static_cast<int>(i)),
                hanabi::surface::option_row(inputW - 8.0f, kRowH, false, 8)
                    .with_label(api::drafts::first_line(d.body))
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("draft_row_" + std::to_string(i)));
            if (row) {
                sd.picked = d.body;
                sd.open = false;
                app.request_composer_focus();
            }
        }
        if (sd.rows.size() > shown)
            div(ctx, mk(menu.ent(), 3),
                ComponentConfig{}
                    .with_label(std::to_string(sd.rows.size() - shown) + " more on the web")
                    .with_size(ComponentSize{percent(1.0f), pixels(18)})
                    .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_debug_name("drafts_popover_more"));
    }

    void render_plan_popover(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, Entity& anchorEnt,
                             const api::Session& session) {
        const bool hasPlan = session.plan && !session.plan->steps.empty();
        const bool hasGoal = session.goal &&
                             session.goal->phase != api::GoalPhase::Cleared;
        if (!hasPlan && !hasGoal) app.planPopoverOpen = false;
        if (!app.planPopoverOpen && !planPopoverWasOpen_) return;

        auto popRoot = mk(parent, 3400);
        RectangleType anchor =
            anchorEnt.get<afterhours::ui::UIComponent>().rect();
        anchor.y -= 24.0f;
        if (!app.planPopoverOpen) {
            afterhours::ui::imm::popover(
                ctx, popRoot, anchor, app.planPopoverOpen,
                afterhours::ui::overlay::Placement::Above);
            planPopoverWasOpen_ = false;
            return;
        }
        planPopoverWasOpen_ = true;

        constexpr float kPopW = 372.0f;
        constexpr float kRowH = 30.0f;
        float popH = 42.0f;
        if (hasGoal) {
            popH += 46.0f;
            if (!session.goal->done_when.empty()) popH += 20.0f;
            if (!session.goal->note.empty()) popH += 20.0f;
        }
        if (hasPlan)
            popH += 30.0f + kRowH * static_cast<float>(session.plan->steps.size());
        popH += 8.0f;

        const auto previousSurface = ctx.theme.surface;
        ctx.theme.surface = theme::panel_bg_2();
        auto pop = afterhours::ui::imm::popover(
            ctx, popRoot, anchor, app.planPopoverOpen,
            afterhours::ui::overlay::Placement::Above,
            hanabi::surface::menu(kPopW, popH, 7)
                .with_padding(Padding{.top = pixels(8),
                                      .right = pixels(10),
                                      .bottom = pixels(8),
                                      .left = pixels(10)})
                .with_debug_name("plan_popover"));
        ctx.theme.surface = previousSurface;
        if (!pop) return;
        publish_popover_occluder(pop.ent());

        const std::string title = hasGoal && hasPlan
                                      ? "Goal and plan"
                                      : (hasPlan ? "Plan" : "Goal");
        div(ctx, mk(pop.ent(), 1),
            ComponentConfig{}
                .with_label(title)
                .with_size(ComponentSize{percent(1.0f), pixels(26)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("plan_popover_title"));

        int key = 10;
        if (hasGoal) {
            const api::SessionGoal& goal = *session.goal;
            const std::string heading =
                std::string("GOAL  ·  ") + goal_phase_label(goal.phase);
            div(ctx, mk(pop.ent(), key++),
                ComponentConfig{}
                    .with_label(heading)
                    .with_size(ComponentSize{percent(1.0f), pixels(18)})
                    .with_transparent_bg()
                    .with_custom_text_color(
                        goal.phase == api::GoalPhase::Blocked
                            ? theme::status_blocked()
                            : (goal.phase == api::GoalPhase::Completed
                                   ? theme::status_review()
                                   : theme::accent()))
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_debug_name("goal_phase"));
            div(ctx, mk(pop.ent(), key++),
                ComponentConfig{}
                    .with_label(goal.objective)
                    .with_size(ComponentSize{percent(1.0f), pixels(24)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("goal_objective"));
            if (!goal.done_when.empty()) {
                div(ctx, mk(pop.ent(), key++),
                    ComponentConfig{}
                        .with_label("Done when: " + goal.done_when)
                        .with_size(ComponentSize{percent(1.0f), pixels(20)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("goal_done_when"));
            }
            if (!goal.note.empty()) {
                div(ctx, mk(pop.ent(), key++),
                    ComponentConfig{}
                        .with_label(goal.note)
                        .with_size(ComponentSize{percent(1.0f), pixels(20)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("goal_note"));
            }
        }

        if (hasPlan) {
            const api::SessionPlan& plan = *session.plan;
            std::string heading = plan.title.empty() ? "PLAN" : plan.title;
            heading += "  ·  " + std::to_string(plan.completed()) + " of " +
                       std::to_string(plan.steps.size());
            div(ctx, mk(pop.ent(), key++),
                ComponentConfig{}
                    .with_label(heading)
                    .with_size(ComponentSize{percent(1.0f), pixels(26)})
                    .with_margin(Margin{.top = pixels(hasGoal ? 4.0f : 0.0f)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("plan_heading"));
            for (size_t i = 0; i < plan.steps.size(); ++i) {
                const auto& step = plan.steps[i];
                const std::string stepText =
                    step.text.empty() ? "(unnamed step)" : step.text;
                const std::string rowText =
                    stepText + "  · " + plan_status_label(step.status);
                auto row = div(ctx, mk(pop.ent(), key++),
                    ComponentConfig{}
                        .with_label(rowText)
                        .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                        .with_transparent_bg()
                        .with_custom_text_color(
                            step.status == api::SessionPlanStep::Status::Cancelled
                                ? theme::text_secondary()
                                : theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_on_draw_fg([status = step.status](RectangleType r) {
                            draw_plan_status(r, status);
                        })
                        .with_debug_name("plan_step_" + std::to_string(i)));
                row.ent().get<afterhours::ui::HasLabel>().set_text_inset(
                    Vector2Type{28.0f, 0.0f});
                row.ent().get<afterhours::ui::HasLabel>().text_x_offset = 23.0f;
            }
        }
    }

    // The tool-fold picker: three modes, per session, written straight to
    // settings. Picking one clears the per-row overrides, because a reader who
    // asks for "Expand all" means all of them and not "all except the four I
    // closed before I found this menu".
    void render_fold_popover(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, Entity& anchorEnt,
                             hanabi::fold::Mode current) {
        constexpr float kRowH = 30.0f;
        constexpr float kPopW = 230.0f;
        const auto& choices = hanabi::fold::all();
        const float popH = kRowH * static_cast<float>(choices.size()) + 8.0f;
        const RectangleType anchor =
            anchorEnt.get<afterhours::ui::UIComponent>().rect();
        auto pop = afterhours::ui::imm::popover(
            ctx, mk(parent, 3500), anchor, app.foldPopoverOpen,
            afterhours::ui::overlay::Placement::Above,
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_padding(Padding{.top = pixels(4), .bottom = pixels(4)})
                .with_roundness(0.25f)
                .with_render_layer(7)
                .with_debug_name("fold_popover"));
        if (!pop) return;
        publish_popover_occluder(pop.ent());
        for (size_t i = 0; i < choices.size(); ++i) {
            const auto& c = choices[i];
            const bool selected = c.mode == current;
            auto row = button(ctx, mk(pop.ent(), static_cast<int>(i)),
                ComponentConfig{}
                    .with_label(std::string(c.name) + "   \xc2\xb7   " +
                                std::string(c.note))
                    .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                    .with_custom_background(selected ? theme::selected_bg()
                                                     : theme::panel_bg_2())
                    .with_custom_hover_bg(
                        theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(selected ? theme::text_primary()
                                                     : theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_padding(Padding{.left = pixels(26)})
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f)
                    .with_render_layer(8)
                    .with_on_draw_fg([selected](RectangleType r) {
                        // Drawn, not typed: Roboto has no geometric shapes and
                        // a codepoint it lacks paints nothing (gap #48).
                        hanabi::glyph::radio(
                            RectangleType{r.x + 8.0f, r.y, 12.0f, r.height},
                            selected,
                            selected ? theme::accent() : theme::text_faint());
                    })
                    .with_debug_name("fold_row_" + std::to_string(i)));
            // The session is resolved when the press lands, not captured: the
            // pane may have switched between build and activation.
            hanabi::ui::act_on_press(row, [&app, mode = c.mode] {
                if (!app.pane().openSession) return;
                Settings::get().set_tool_fold(app.pane().openSession->summary.id,
                                              hanabi::fold::to_int(mode));
                // The sub-agent rollup shares this set but is not a tool row,
                // so its own disclosure is left exactly as the reader left it.
                const bool subs = app.expandedPiles.count("__subagents__") != 0;
                app.expandedPiles.clear();
                app.collapsedPiles.clear();
                if (subs) app.expandedPiles.insert("__subagents__");
                model::transcript_ledgers().mark_all_dirty();
                app.foldPopoverOpen = false;
            });
        }
    }

    void render_node_popover(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app, Entity& anchorEnt,
                             const api::Session* session) {
        constexpr float kRowH = 30.0f;
        constexpr float kPopW = 300.0f;
        const std::vector<api::NodeInfo>& roster = app.nodeRoster;
        std::string note;
        if (!app.nodeRosterLoaded) note = "Looking for your nodes\xe2\x80\xa6";
        else if (!app.nodeRosterError.empty()) note = app.nodeRosterError;
        else if (roster.empty()) note = "No node is announcing";
        else if (!app.nodeAttachError.empty()) note = app.nodeAttachError;
        const size_t rows = roster.size() + (note.empty() ? 0 : 1);
        const float popH = kRowH * static_cast<float>(rows) + 8.0f;
        const RectangleType anchor =
            anchorEnt.get<afterhours::ui::UIComponent>().rect();
        auto pop = afterhours::ui::imm::popover(
            ctx, mk(parent, 3600), anchor, app.nodePopoverOpen,
            afterhours::ui::overlay::Placement::Above,
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_padding(Padding{.top = pixels(4), .bottom = pixels(4)})
                .with_roundness(0.25f)
                .with_render_layer(7)
                .with_debug_name("node_popover"));
        if (!pop) return;
        publish_popover_occluder(pop.ent());
        int slot = 0;
        if (!note.empty()) {
            auto noteRow = div(ctx, mk(pop.ent(), 900),
                ComponentConfig{}
                    .with_label(fmtutil::ellipsize(note, 60))
                    .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_render_layer(8)
                    .with_debug_name("node_popover_note"));
            noteRow.ent().get<afterhours::ui::HasLabel>().text_x_offset = 7.0f;
        }
        const bool attaching = app.nodeAttachFuture.valid();
        for (size_t i = 0; i < roster.size(); ++i) {
            const api::NodeInfo& n = roster[i];
            bool selected = false;
            if (session) {
                selected = std::find(session->attached_nodes.begin(),
                                     session->attached_nodes.end(),
                                     n.id) != session->attached_nodes.end();
            } else {
                selected = n.id == app.pendingNodeId;
            }
            std::string label = n.id;
            std::string facts;
            if (!n.os.empty()) facts = n.os;
            if (!n.host_class.empty())
                facts += (facts.empty() ? "" : " ") + n.host_class;
            if (!facts.empty()) label += "   \xc2\xb7   " + facts;
            auto row = button(ctx, mk(pop.ent(), slot++),
                ComponentConfig{}
                    .with_label(fmtutil::ellipsize(label, 48))
                    .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                    .with_custom_background(selected ? theme::selected_bg()
                                                     : theme::panel_bg_2())
                    .with_custom_hover_bg(
                        theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(selected ? theme::text_primary()
                                                     : theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f)
                    .with_render_layer(8)
                    .with_on_draw_fg([selected](RectangleType r) {
                        hanabi::glyph::radio(
                            RectangleType{r.x + 8.0f, r.y, 12.0f, r.height},
                            selected,
                            selected ? theme::accent() : theme::text_faint());
                    })
                    .with_debug_name("node_row_" + std::to_string(i)));
            row.ent().get<afterhours::ui::HasLabel>().text_x_offset = 21.0f;
            // The intended target is captured BY VALUE at build time: the
            // session id this row was drawn for, and this node's id. A press
            // that lands after the pane switched still acts on the row the
            // reader saw, never on whatever is open now.
            const std::string sid = session ? session->summary.id : std::string();
            hanabi::ui::act_on_press(
                row, [&app, sid, nid = n.id, selected, attaching] {
                    if (!sid.empty()) {
                        if (selected || attaching) return;
                        std::shared_ptr<api::Client> c = app.client;
                        app.nodeAttachSession = sid;
                        app.nodeAttachError.clear();
                        app.nodeAttachFuture = std::async(
                            std::launch::async,
                            [c, sid, nid] { return c->attach_node(sid, nid); });
                        app.nodePopoverOpen = false;
                    } else {
                        app.pendingNodeId = selected ? std::string() : nid;
                        app.nodePopoverOpen = false;
                    }
                });
        }
    }

    // The strip's rungs and chip labels: src/ecs/composer_strip.h (pure, so
    // tests/unit/test_composer_strip.cpp can hold them to the reference's rules).
    using StripFit = ecs::model::StripFit;
    static StripFit strip_fit(float paneW) { return ecs::model::strip_fit(paneW); }
    static std::string sub_agents_chip_label(int total, int running, const StripFit& fit) {
        return ecs::model::sub_agents_chip_label(total, running, fit);
    }
    static std::string nodes_chip_label(std::size_t n, const StripFit& fit) {
        return ecs::model::nodes_chip_label(n, fit);
    }
    static std::string skills_chip_label(std::size_t distinct, const StripFit& fit) {
        return ecs::model::skills_chip_label(distinct, fit);
    }
    static std::size_t distinct_skills_loaded(const api::Session& s) {
        return ecs::model::distinct_skills_loaded(s);
    }

    // One strip chip, the reference's StripChipFace: a glyph and a label, no outline
    // ("an outlined capsule made the two counting chips the loudest things in
    // a row"). The label's ink is the chip's tint; the glyph shares it.
    static ComponentConfig strip_chip_cfg(const std::string& label,
                                          const char* icon, theme::Color tint,
                                          const std::string& debugName) {
        constexpr float kIcon = 12.0f;
        constexpr float kIconGap = 4.0f;
        constexpr float kPad = 4.0f;
        const float textX = kPad + kIcon + kIconGap;
        std::string iconName = icon;
        return ComponentConfig{}
            .with_label(label)
            .with_size(ComponentSize{
                pixels(textX + theme::text_px(label, theme::type::STRIP_LABEL) + kPad),
                pixels(hanabi::control::kComfortableHitTarget)})
            .with_margin(Margin{.right = pixels(6)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
            .with_custom_text_color(tint)
            .with_font_size(theme::type::STRIP_LABEL)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_alignment(TextAlignment::Left)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_on_draw_fg([iconName, tint](RectangleType rr) {
                hanabi::icons::draw_at(iconName, rr.x + kPad + kIcon * 0.5f,
                                       rr.y + rr.height * 0.5f, kIcon, tint);
            })
            .with_debug_name(debugName);
    }
    static constexpr float kStripChipTextX = 4.0f + 12.0f + 4.0f;

    void render_composer(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, int paneIndex, float paneW,
                         float composerH, bool kickoff = false,
                         float absX = -1.0f, float absY = -1.0f) {
        (void)kickoff;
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
        Pane& ownPane = app.panes[static_cast<std::size_t>(paneIndex)];
        // Which composer is THE composer, for naming and for the widgets
        // that only one pane may own. Normally the focused pane's -- but a
        // pane showing a surface HAS no composer, so when the caret is over
        // there the live composer is the other pane's, and it takes the
        // plain name rather than leaving the only usable box called
        // "_other".
        const int focused = app.clamp_pane(app.focusedPane);
        const bool focusedIsSurface =
            model::is_surface_tab(app.panes[static_cast<std::size_t>(focused)].selectedId);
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
            app.client && app.client->supports_stream()) {
            if (const char* d = std::getenv("HANABI_STREAM_DEMO"); d && *d) {
                streamDemoFired = true;
                app.requestStream = snapshot_composer_message(app, d,
                                                              composerTarget);
            }
        }

        const bool canSend = app.client && app.client->supports_send();
        const bool canStream = app.client && app.client->supports_stream();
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
            AppComponent::ComposerSubmission submitted =
                std::move(*app.composerSubmit);
            app.composerSubmit.reset();
            const api::OutgoingTarget& target = submitted.message.target;
            const int paneIndex = app.clamp_pane(target.pane_index);
            const Pane& owner = app.panes[static_cast<std::size_t>(paneIndex)];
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
                // The refused text goes back to the slot it was typed in,
                // which need not be the one being drawn: in a split the other
                // pane's Enter lands here too.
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
                                     submitted.withCmd))) {
                if ((hanabi::slash::is_command_text(submitted.message.text) &&
                     !hanabi::slash::sends_as_text(submitted.message.text, app.slashMenuOpen)) ||
                    (app.mentionMenuOpen && app.mentionMenuPane == paneIndex &&
                     hanabi::mention::span_start(submitted.message.text))) {
                    slashSubmit = std::move(submitted);
                } else if (model::PaneState& qs = staged_state(target);
                           qs.editingQueued != 0 && app.queued_by_id(qs.editingQueued) != nullptr) {
                    // A queued message open for editing: Return REWRITES it in
                    // place -- same place in the queue, no new send -- and the
                    // composer goes back to the draft the walk started from.
                    AppComponent::PendingSend* q = app.queued_by_id(qs.editingQueued);
                    const std::string text = submitted.message.text;
                    if (!q->message.local_id.empty())
                        api::disk_cache::outbox_remove_message(q->sessionId, q->message.local_id);
                    q->message.text = text;
                    q->prompt = text;
                    api::disk_cache::outbox_add(q->sessionId, q->message);
                    qs.editingQueued = 0;
                    qs.walkIndex = 0;
                    if (target == composerTarget) restoreFieldAfterSubmit = qs.stashedDraft;
                    else qs.replyDraft = qs.stashedDraft;
                    app.raise_toast("Queued message updated", std::string(),
                                    AppComponent::ToastUndo::None);
                } else if (submitted.chord == AppComponent::SendChord::QueueThisOne &&
                           !target.session_id.empty() && (canStream || canSend)) {
                    remember_composer_snapshot(submitted.message);
                    consume_composer_snapshot(submitted.message);
                    api::disk_cache::outbox_add(target.session_id, submitted.message);
                    app.enqueue_send(target.session_id, std::move(submitted.message));
                    app.slashNotice =
                        std::to_string(app.pending_send_count(target.session_id)) + " queued";
                    app.slashNoticePane = paneIndex;
                    clearFieldAfterSubmit = target == composerTarget;
                } else if (canStream || canSend) {
                    remember_composer_snapshot(submitted.message);
                    consume_composer_snapshot(submitted.message);
                    if (target.session_id.empty()) {
                        Pane& launching = app.panes[static_cast<std::size_t>(paneIndex)];
                        if (launching.nextAutocompactPct > 0 && submitted.message.launch.autocompactPct == 0)
                            submitted.message.launch.autocompactPct = launching.nextAutocompactPct;
                        launching.nextAutocompactPct = 0;
                        app.request_kickoff(std::move(submitted.message));
                    } else if (canStream)
                        app.requestStream = std::move(submitted.message);
                    else
                        app.requestSend = std::move(submitted.message);
                    clearFieldAfterSubmit = target == composerTarget;
                }
            }
        }
        // "Sending" covers BOTH the synchronous reply in flight and a live
        // stream draining into this thread — either disables the composer. In
        // kickoff mode it's the create_session round-trip (kickoffPending).
        const bool sending = targetKickoff ? app.kickoffPending
                                            : app.sending_for(openId);
        const bool hasText = !replyDraft.empty();
        const size_t queued = targetKickoff ? 0 : app.pending_send_count(openId);
        // The loader QUEUES a send that arrives while one is in flight (FIFO,
        // drained when the current turn finishes), so Send stays enabled during
        // a send — you can line up the next message. Only truly-unavailable
        // (no backend / empty field) disables it. Kickoff needs supports_send
        // (create_session shares the chat_path) and no in-flight kickoff.
        const bool sendEnabled =
            targetKickoff ? (canSend && hasText && !app.kickoffPending)
                          : (canSend && hasText && !brake.refuses_input);

        // Center the composer's CONTENT under the reading column. Two numbers,
        // not one, because Puffin's composer is a column inside a column: the
        // pane centres a 768pt band (`AgentcloudTranscriptView.columnWidth`,
        // which the transcript uses too) and the composer then insets itself
        // 12pt inside that band (`.padding(.horizontal, 12)` on its VStack).
        // The earlier single 720 was a guess off the picture and put every
        // horizontal edge in this strip ~12px in from the reference: measured
        // on ref/01_home.png the input box is x=357..1072 and the pill row ends
        // at x=1099, which is 768/2 either side of the pane centre less the 12.
        // Written as the two constants it came from so the next person reading
        // it can check them against Puffin's source rather than against a
        // downsample.
        float composerGutter =
            (paneW - read_column(paneW)) * 0.5f + kComposerColInset;
        if (composerGutter < kContentInset) composerGutter = kContentInset;

        auto barCfg = ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(composerH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                // NO padding on the bar itself, and the gutter carried by each
                // content row instead. The bar used to own it, which made the
                // hairline below a child of the padded box and therefore only
                // as wide as the reading column — a 720px rule floating in a
                // 899px pane. Puffin's `Divider()` is a SIBLING of the padded
                // composer, so its rule runs the whole pane width and the
                // strip reads as a footer rather than as a card. Moving the
                // padding down one level is the only way to get both from one
                // flex column.
                //
                // No top padding either: Puffin's composer opens with that
                // rule flush to the top of the strip, and everything below is
                // measured from it (measured on the reference: rule y=851,
                // pill row y=861..878, input box y=884..930).
                .with_padding(Padding{.top = pixels(0),
                                      .right = pixels(0),
                                      .bottom = pixels(0),
                                      .left = pixels(0)})
                .with_custom_background(theme::panel_bg())
                .with_roundness(0.0f)
                // Render ABOVE the content (layer 2 > the content's default/1)
                // so a transcript whose scroll content overflows its clip can
                // never paint over the composer — it is always on top and
                // always visible (Gabe: "it should just always render").
                .with_render_layer(2)
                .with_debug_name(cname("composer_bar"));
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
        // IN FLIGHT: dim and lock. Send was already disabled, but the field
        // stayed live, so a reader could keep typing into a composer whose
        // create was already running -- and Enter reached the router (see the
        // guard above). The draft is deliberately KEPT, the way the reference
        // keeps it: this is a lock, not a clear.
        const bool createLocked = targetKickoff && app.kickoffPending;
        if (createLocked) barCfg = barCfg.with_opacity(0.55f);
        app.lastComposerPaneW = paneW;
        auto bar = div(ctx, mk(parent, 3 + paneIndex * 64), barCfg);

        // A hairline top border sold via a 1px divider row so the composer
        // reads as a distinct footer strip separated from the message column.
        // Flush to the top of the strip (the reference's rule is at y=851, the
        // strip's first pixel); the 9px breathing space belongs to the meter
        // row below. percent(1.0f) of an UNPADDED bar, so it spans the whole
        // pane the way Puffin's does — see the padding note above.
        div(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(1)})
                .with_custom_background(theme::border())
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_divider")));

        // The ask card reads the FOCUSED pane's ask and resolves it there; one
        // card, under the active composer, until ask ownership is parameterised
        // by pane.
        if (activeComposer) render_ask_card(ctx, bar, app, composerGutter);

        // Whether Send is really STEER: the agent is running and the backend
        // can interrupt it. Read here because both the meter row's caption
        // (below) and the send button (further down) turn on it.
        const bool steerMode =
            !targetKickoff && app.should_steer(composerTarget);

        // Meta row ABOVE the input: the model label and the capacity meter at
        // the left, the control pills at the right — Puffin's arrangement
        // (measured on the reference: the label starts at x=359, the meter
        // track is 48x5 at x=441, and the pill row ends at x=1099, all of them
        // centred on y=869).
        //
        // The gutter lives here rather than on the bar so the hairline above
        // can span the pane; the extra 2px is Puffin's own
        // `StripMetrics.horizontalPadding`, which insets the strip inside the
        // composer's 12 and is what puts the last pill's edge at 1099 instead
        // of at the content edge.
        const bool compactComposer = paneW < 560.0f;
        if (compactComposer) {
            app.foldPopoverOpen = false;
        }
        auto meta = div(ctx, mk(bar.ent(), 3),
            ComponentConfig{}
                .with_size(ComponentSize{
                    percent(1.0f), pixels(hanabi::control::kComfortableHitTarget)})
                .with_margin(Margin{.top = pixels(4)})
                .with_padding(Padding{.right = pixels(composerGutter + 2.0f),
                                      .left = pixels(composerGutter + 2.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::SpaceBetween)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_meta")));
        // LEFT cluster: the context meter and the status caption. Puffin puts
        // a track + a "0%" figure here; hanabi's figure is a token count over
        // the compaction budget, which three tests assert by text.
        auto leftMeta = div(ctx, mk(meta.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{
                    children(), pixels(hanabi::control::kComfortableHitTarget)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_leftmeta")));

        // RIGHT cluster: the live controls. Puffin's three pills are `Tools`,
        // `Thinking`, `Deliveries`; hanabi's are the model picker, the effort
        // picker and the tool-fold mode. Same place, same pill shape, and they
        // still open their popovers — the words differ because the controls
        // do (see the report).
        auto rightMeta = div(ctx, mk(meta.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{
                    children(), pixels(hanabi::control::kComfortableHitTarget)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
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
        // This looked like losing an affordance and is not. Puffin's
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
        const StripFit fit = strip_fit(paneW);
        const api::Session* stripSession =
            ownPane.openSession ? &*ownPane.openSession : nullptr;
        if (stripSession && stripSession->summary.sub_agent_count > 0) {
            const int total = stripSession->summary.sub_agent_count;
            const int running = stripSession->summary.sub_agent_running_count;
            const std::string label = sub_agents_chip_label(total, running, fit);
            // the reference tints the face with the running group's accent while a
            // child runs, the muted ink otherwise (SubAgentChip.faceColor).
            const theme::Color tint =
                running > 0 ? theme::accent() : theme::text_secondary();
            auto subChip = button(ctx, mk(leftMeta.ent(), 21),
                strip_chip_cfg(label, "subagents", tint, cname("composer_subagents")));
            if (subChip.ent().has<afterhours::ui::HasLabel>())
                subChip.ent().get<afterhours::ui::HasLabel>().text_x_offset =
                    kStripChipTextX - kLabelInset;
            // the reference opens the sub-agent roster; hanabi's roster is the
            // sub-agent sidebar, so the chip opens (or closes) that.
            if (subChip) {
                app.subagentSidebarOpen = !app.subagentSidebarOpen;
                Settings::get().set_subagent_sidebar_open(app.subagentSidebarOpen);
            }
        }
        {
            std::size_t n = 0;
            if (stripSession) n = stripSession->attached_nodes.size();
            else if (!app.pendingNodeId.empty()) n = 1;
            const std::string nodeText = nodes_chip_label(n, fit);
            auto nodeChip = button(ctx, mk(leftMeta.ent(), 22),
                strip_chip_cfg(nodeText, "node", theme::text_secondary(),
                               cname("composer_nodes")));
            if (nodeChip.ent().has<afterhours::ui::HasLabel>())
                nodeChip.ent().get<afterhours::ui::HasLabel>().text_x_offset =
                    kStripChipTextX - kLabelInset;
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
        {
            // ONE chip, the reference's: the session's model, with its effort
            // pin in parentheses when it has one (ChipSegments: name + effort).
            // No session yet (kickoff): the Settings default for new tasks is
            // what the next conversation will start with, so that is the name
            // shown -- the panel then says the rows cannot act until the
            // conversation exists.
            const api::Session::ServingModel* serving =
                ownPane.openSession ? &ownPane.openSession->model : nullptr;
            const bool servingKnown = serving && !serving->serving.empty();
            // The chip names what RUNS -- the pin, or the default it resolves
            // to (the reference's chip: "Opus 5 (high)" on an untuned session).
            // With no session yet, the launch default the next conversation
            // starts with; "default" there means the server's own choice.
            std::string modelText = hanabi::models::display_name(
                servingKnown ? serving->serving
                             : (serving && !serving->requested.empty()
                                    ? serving->requested
                                    : Settings::get().get_default_model()));
            if (serving && !serving->requested_effort.empty())
                modelText += " (" + serving->requested_effort + ")";
            const bool fellBack = servingKnown && serving->fallback;
            if (fellBack) modelText += " (fell back)";
            auto modelChip = button(ctx, mk(leftMeta.ent(), 1),
                ComponentConfig{}
                    .with_label(modelText)
                    .with_size(ComponentSize{pixels(run_box(modelText, 0.0f)),
                                             pixels(hanabi::control::kComfortableHitTarget)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(fellBack ? theme::status_review()
                                                     : theme::text_secondary())
                    .with_font_size(theme::type::STRIP_LABEL)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_alignment(TextAlignment::Left)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name(cname("composer_model")));
            if (modelChip) {
                app.modelPopoverOpen = !app.modelPopoverOpen;
                app.composerPopoverPane = paneIndex;
            }
            if (app.escape == EscapeIntent::CloseModelPicker)
                app.modelPopoverOpen = false;
            if (ownsPopovers)
                render_model_popover(ctx, parent, app, modelChip.ent(), ownPane);
        }

        const bool uploadCancelable =
            app.transfer &&
            app.transfer->phase.load() ==
                static_cast<int>(api::UploadPhase::Uploading) &&
            app.transfer->sentBytes.load() < app.transfer->totalBytes.load();
        if (!compactComposer) {
            // the reference's strip has no attach button: files arrive by drop and
            // paste, which hanabi also takes (AttachmentIntakeSystem). The
            // button stays because it is the one pointer path to the file
            // picker -- as a bare glyph at the strip's right, where the reference
            // keeps its own optional controls, rather than a worded pill.
            auto attachButton = button(ctx, mk(rightMeta.ent(), 1),
                ComponentConfig{}
                    .with_label("")
                    .with_size(ComponentSize{
                        pixels(hanabi::control::kComfortableHitTarget),
                        pixels(hanabi::control::kComfortableHitTarget)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_on_draw_fg([](RectangleType rr) {
                        hanabi::icons::draw_at("paperclip",
                                               rr.x + rr.width * 0.5f,
                                               rr.y + rr.height * 0.5f, 13.0f,
                                               theme::text_secondary());
                    })
                    .with_debug_name(cname("composer_attach")));
            hanabi::a11y::set_name(attachButton.ent(), "Attach files");
            if (attachButton) native_pick_attachments();
            if (uploadCancelable) {
                auto cancel = button(ctx, mk(rightMeta.ent(), 4),
                    ComponentConfig{}
                        .with_label("Cancel upload")
                        .with_size(ComponentSize{
                            pixels(92),
                            pixels(hanabi::control::kComfortableHitTarget)})
                        .with_margin(Margin{.left = pixels(4)})
                        .with_transparent_bg()
                        .with_border(theme::border(), pixels(1.0f))
                        .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::STRIP_LABEL)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_alignment(TextAlignment::Center)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(9.0f)
                        .with_debug_name(cname("composer_upload_cancel")));
                if (cancel) app.transfer->cancel.store(true);
            }
        }

        if (ownPane.openSession && !compactComposer) {
            // the reference draws its disclosure chips (Tools / Thinking /
            // Deliveries) only behind a preference and the reference has
            // them off; hanabi's tool-fold control has no such preference
            // yet and five scripts drive it, so it stays -- in the chip
            // face the rest of the strip wears, not the old outlined pill.
            const hanabi::fold::Mode currentFold = fold_mode();
            const std::string foldText =
                "Tools: " + hanabi::fold::chip_label(currentFold);
            auto foldChip = button(ctx, mk(rightMeta.ent(), 3),
                strip_chip_cfg(foldText, "layers", theme::text_secondary(),
                               cname("composer_fold"))
                    .with_margin(Margin{.left = pixels(4), .right = pixels(0)}));
            if (foldChip.ent().has<afterhours::ui::HasLabel>())
                foldChip.ent().get<afterhours::ui::HasLabel>().text_x_offset =
                    kStripChipTextX - kLabelInset;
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

        // A brake outranks the slash notice: the notice is a transient answer
        // to something the reader just typed, and the brake is the reason the
        // thing they typed will not be answered at all.
        if (escapeArmed)
            caption = model::armed_hint_for(escapeIn);
        else if (brake.engaged)
            caption = brake.caption;
        else if (noticeHere)
            caption = notices.visible();
        else if (!canSend)
            caption =
                "read-only — this backend doesn't support replies";
        else if (app.transfer && app.transfer->phase.load() >= 0 &&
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
        }
        else if (history.editingQueued != 0)
            caption = "Editing a queued message \xc2\xb7 Return saves it \xc2\xb7 \xe2\x86\x93 goes back";
        else if (sending && queued > 0)
            caption = "sending\xe2\x80\xa6  \xc2\xb7  " +
                      std::to_string(queued) + " queued";
        else if (sending)
            caption = "sending\xe2\x80\xa6";
        else if (queued > 0)
            caption = std::to_string(queued) + " queued";
        else if (hasText) {
            // Discoverability: when there's text to send and we're idle, tell
            // the user which key sends (the fix for "HOW DO I SEND A MESSAGE" —
            // the composer now sends on a keystroke, not just the button
            // click). The hint names the key that is CONFIGURED: telling
            // someone who moved the setting to Cmd+Return that Enter sends is
            // worse than saying nothing, because they will believe it.
            // (canSend is provably true here — the !canSend arm returned above.)
            const char* key = Settings::get().get_send_key() ==
                                      hanabi::kSendKeyCmdReturn
                                  ? "Cmd+Return"
                                  : "Enter";
            caption = std::string(key) + (steerMode ? " to steer" : " to send");
        }
        // Conversation size against the budget that will compact it. The
        // numerator is the provider's own count when the backend reports one
        // and a chars/4 estimate otherwise, and only the estimate wears a "~".
        // The denominator is the session's compaction budget, or the declared
        // one for a backend that reports none; with neither, the bar is absent
        // rather than filled to something invented.
        if (!compactComposer && canSend && ownPane.openSession) {
            const api::ContextUsage& usage = ownPane.openSession->context;
            const bool counted = usage.counted();
            const int64_t tok =
                counted ? usage.used_tokens : estimated_tokens(*ownPane.openSession);
            const int64_t budget = usage.has_denominator()
                                       ? usage.budget_tokens
                                       : app.configuredContextBudget;
            if (tok > 0) {
                std::string label = counted
                                        ? fmtutil::compact_count(tok)
                                        : "~" + fmtutil::compact_count(tok);
                if (budget > 0)
                    label += " / " + fmtutil::compact_count(budget);
                label += " tokens";
                // A reading the server has not caught up with says so. Hiding
                // it would present a stale number as a live one.
                if (usage.stale) label += " \xc2\xb7 stale";
                // Puffin's order, left to right: the track first, then the
                // figure. Measured on the reference: the track is 48x5 at
                // x=441..489 — 10px after the model label — and the figure
                // starts 4px later at x=493. Its `contextMeter` is a 48x5
                // `Capsule` in an `HStack(spacing: 4)`, and the 10 is the
                // strip's own `StripMetrics.spacing`.
                if (budget > 0) {
                    const float frac =
                        std::min(1.0f, static_cast<float>(tok) /
                                           static_cast<float>(budget));
                    // The meter is the popover's anchor (the reference's
                    // ContextPopover hangs off it): a press opens the context
                    // popover; the bar keeps its 48x5 paint.
                    auto meter = button(ctx, mk(leftMeta.ent(), 13),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(48), pixels(5)})
                            // 10 from the text that precedes it — Puffin's
                            // `StripMetrics.spacing` — less the 5 the effort
                            // run's box already carries past its last glyph.
                            .with_margin(Margin{.left = pixels(5)})
                            .with_custom_background(theme::panel_bg_2())
                            .with_custom_hover_bg(theme::panel_bg_2())
                            .with_roundness(0.5f)
                            .with_cursor(afterhours::ui::CursorType::Pointer)
                            .with_click_activation(ClickActivationMode::Press)
                            .with_on_draw_fg([frac](RectangleType rr) {
                                float w = rr.width * frac;
                                if (w < 2.0f) w = 2.0f;
                                afterhours::draw_rectangle_rounded(
                                    RectangleType{rr.x, rr.y, w, rr.height},
                                    0.5f, 6,
                                    theme::over(theme::accent(),
                                                theme::panel_bg_2()));
                            })
                            .with_debug_name(cname("composer_meter")));
                    hanabi::a11y::set_name(meter.ent(), "Context: " + label);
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
                div(ctx, mk(leftMeta.ent(), 12),
                    ComponentConfig{}
                        .with_label(label)
                        // Measured, not children()-sized, for the reason in
                        // the kLabelInset note: a label is not a child and a
                        // children()-sized box cannot see it.
                        .with_size(ComponentSize{
                            pixels(run_box(label, kLabelInset)), pixels(16)})
                        // Puffin's figure sits 4 after the meter; 4 is inside
                        // the 5 the label's own inset already spends, so the
                        // margin is nothing. With no meter to follow, it takes
                        // the strip's 10 less that same inset.
                        .with_margin(Margin{.left = pixels(budget > 0 ? 0 : 5)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::STRIP_LABEL)
                        .with_alignment(TextAlignment::Left)
                        .with_debug_name(cname("composer_size")));
            }
        }

        // The status caption rides at the end of the left cluster: what is
        // happening, or which key sends. Puffin has no equivalent — its strip
        // is meter and pills only — but the key hint is the fix for "HOW DO I
        // SEND A MESSAGE" and a scripted test asserts it.
        if (AppComponent::halt_log_on() && app.captionLogArm.count(openId))
            std::fprintf(stderr, "[halt] status_div pane=%d built=%d caption='%s'\n",
                         composerTarget.pane_index, caption.empty() ? 0 : 1, caption.c_str());
        if (!caption.empty()) {
            // A notice carries the server's own sentence and can be as long
            // as the server likes. Every other caption here is a few words and
            // sizes to its children; a notice is bounded and ellipsised,
            // because a caption that grows without limit pushes the Attach
            // pill and the pickers off the right edge of the pane.
            const bool serverSentence = noticeHere && caption == notices.visible();
            const float noticeW = std::min(
                theme::text_px(caption, theme::type::STRIP_LABEL) + kLabelInset,
                std::max(160.0f, paneW * 0.42f));
            div(ctx, mk(leftMeta.ent(), 11),
                ComponentConfig{}
                    .with_label(caption)
                    .with_size(serverSentence
                                   ? ComponentSize{pixels(noticeW), pixels(16)}
                                   : ComponentSize{children(), pixels(16)})
                    .with_text_overflow(serverSentence ? TextOverflow::Ellipsis
                                                       : TextOverflow::Clip)
                    .with_margin(Margin{.left = pixels(10)})
                    .with_transparent_bg()
                    // A brake reads at the secondary weight, not the faint
                    // one every other caption uses: the faint token is for
                    // hints the reader may ignore, and this is the reason
                    // their message will not be answered.
                    .with_custom_text_color(brake.engaged
                                                ? theme::text_secondary()
                                                : theme::text_faint())
                    .with_font_size(theme::type::STRIP_LABEL)
                    .with_alignment(TextAlignment::Left)
                    .with_debug_name(cname("composer_status")));
        }
        // DISMISS. It clears exactly the slot that is showing, so the next
        // notice takes the row rather than everything vanishing at once. Only
        // a notice gets one: the live-status arms below (sending, uploading,
        // the send-key hint) are conditions, and dismissing a condition would
        // only hide it until the next frame put it back.
        if (noticeHere && caption == notices.visible()) {
            auto dismiss = button(ctx, mk(leftMeta.ent(), 20),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(16), pixels(16)})
                    .with_margin(Margin{.left = pixels(4)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_on_draw_fg(hanabi::icons::draw_fg(
                        "close", "\xc3\x97", theme::text_faint(), 11.0f))
                    .with_debug_name(cname("composer_notice_dismiss")));
            hanabi::a11y::set_name(dismiss.ent(), "Dismiss this notice");
            if (dismiss) app.requestComposerNoticeDismiss = true;
        }
        // RETRY. Offered only for a failure the server stated, because a
        // repeat of an unknown fate is how a reader ends up with two
        // conversations (api/create_outcome.h). It does not carry its own copy
        // of the send: it presses the composer's own Send, one frame later, so
        // there is one submit path and a retry cannot drift from it.
        if (restoreHere && app.composerRestore.offerRetry) {
            const std::string retryText = "Retry";
            auto retry = button(ctx, mk(leftMeta.ent(), 21),
                ComponentConfig{}
                    .with_label(retryText)
                    .with_size(ComponentSize{pixels(run_box(retryText, 6.0f)),
                                             pixels(16)})
                    .with_margin(Margin{.left = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(theme::accent())
                    .with_font_size(theme::type::STRIP_LABEL)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_alignment(TextAlignment::Left)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name(cname("composer_retry")));
            if (retry) app.requestComposerRetry = true;
        }
        // Add the selection to the chat (kt-tlnb): it goes into THIS
        // composer's draft -- fenced when it is code, quoted when it is prose
        // -- after whatever was typed, and the selection is spent. The press
        // on the chip is itself a press outside the text, which drops the
        // selection before the chip's activation lands a frame or two later
        // (text_select::end_frame), so the chip stays a few frames on the
        // copy taken while the selection stood.
        if (hanabi::text_select::selected_text().empty() && app.chatSelectionGrace > 0 &&
            --app.chatSelectionGrace == 0)
            app.chatSelection.clear();
        if (!app.chatSelection.empty()) {
            auto add = button(ctx, mk(leftMeta.ent(), 15),
                strip_chip_cfg("Add to chat", "chat_bubbles", theme::text_secondary(),
                               cname("composer_add_selection")));
            if (add.ent().has<afterhours::ui::HasLabel>())
                add.ent().get<afterhours::ui::HasLabel>().text_x_offset = kStripChipTextX - kLabelInset;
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
            !sel.empty()) {
            div(ctx, mk(leftMeta.ent(), 14),
                ComponentConfig{}
                    .with_label(std::to_string(sel.size()) + " selected")
                    .with_size(ComponentSize{children(), pixels(16)})
                    .with_margin(Margin{.left = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::STRIP_LABEL)
                    .with_alignment(TextAlignment::Left)
                    .with_debug_name(cname("composer_selected")));
            if (sel != app.chatSelection) app.chatSelection = sel;
            app.chatSelectionGrace = 4;
        }

        const auto& attachmentState = staged_state(composerTarget);
        if (attachmentState.attachments.empty() ||
            composerH + 0.5f >=
                kComposerBaseH + attachmentState.attachmentLayoutHeight)
            render_attachments(ctx, bar.ent(), app, composerGutter,
                               composerTarget, cname("composer_attachments"));

        // Puffin's input is an OUTLINED box on the window colour, with a 19px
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
        constexpr float kSendDia = hanabi::control::kComfortableHitTarget;
        constexpr float kSendGap = 9.0f;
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
        if (stripSession) {
            const std::size_t skills = distinct_skills_loaded(*stripSession);
            if (skills > 0) {
                const std::string label = skills_chip_label(skills, fit);
                auto skillChip = button(ctx, mk(leftMeta.ent(), 23),
                    strip_chip_cfg(label, "skills", theme::text_secondary(),
                                   cname("composer_skills")));
                if (skillChip.ent().has<afterhours::ui::HasLabel>())
                    skillChip.ent().get<afterhours::ui::HasLabel>().text_x_offset =
                        kStripChipTextX - kLabelInset;
            }
        }
        // New Thread, where the viewer's gate admits: the Sensitive choice
        // (the reference's three-value mode). Off is Standard; "may ask"
        // reserves the transition and a person still approves (0.8.3);
        // "start" is born Sensitive -- the first message already runs under
        // the policy, permanently (the reference's bornSensitiveLabel).
        // The chip cycles off -> may ask -> start -> off.
        if (targetKickoff && app.sensitiveGate == AppComponent::Gate::Admitted) {
            const bool born = app.newThreadBornSensitive;
            const bool ask = !born && app.newThreadSensitiveAsk;
            const bool on = born || ask;
            auto sens = button(ctx, mk(leftMeta.ent(), 24),
                strip_chip_cfg(born ? "Sensitive: start" : ask ? "Sensitive: may ask"
                                                               : "Sensitive: off",
                               "hand",
                               on ? theme::text_primary() : theme::text_secondary(),
                               cname("composer_sensitive")));
            if (sens.ent().has<afterhours::ui::HasLabel>())
                sens.ent().get<afterhours::ui::HasLabel>().text_x_offset =
                    kStripChipTextX - kLabelInset;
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
        if (stripSession) {
            const auto& changed = changes_for(*stripSession);
            if (!changed.empty()) {
                const auto sum = api::changes::summary(changed);
                const std::string label = api::changes::chip_label(sum);
                auto filesChip = button(ctx, mk(leftMeta.ent(), 25),
                    strip_chip_cfg(label, "layers", theme::text_secondary(),
                                   cname("composer_changes")));
                if (filesChip.ent().has<afterhours::ui::HasLabel>())
                    filesChip.ent().get<afterhours::ui::HasLabel>().text_x_offset =
                        kStripChipTextX - kLabelInset;
                if (filesChip) {
                    app.changesPopoverOpen = !app.changesPopoverOpen;
                    app.composerPopoverPane = paneIndex;
                }
                if (app.escape == EscapeIntent::CloseChangesPanel)
                    app.changesPopoverOpen = false;
                if (ownsPopovers)
                    render_changes_popover(ctx, parent, app, filesChip.ent(), changed);
            } else if (ownsPopovers) {
                app.changesPopoverOpen = false;
            }
        }
        const bool hasPlan = stripSession && stripSession->plan &&
                             !stripSession->plan->steps.empty();
        const bool hasGoal = stripSession && stripSession->goal &&
                             stripSession->goal->phase != api::GoalPhase::Cleared;
        if (hasPlan || hasGoal) {
            const std::string planText =
                hasPlan ? stripSession->plan->chip_label() : std::string("Goal");
            auto planChip = button(ctx, mk(leftMeta.ent(), 24),
                strip_chip_cfg(planText, "checklist", theme::text_secondary(),
                               cname("composer_plan")));
            if (planChip.ent().has<afterhours::ui::HasLabel>())
                planChip.ent().get<afterhours::ui::HasLabel>().text_x_offset =
                    kStripChipTextX - kLabelInset;
            if (planChip) {
                app.planPopoverOpen = !app.planPopoverOpen;
                app.composerPopoverPane = paneIndex;
            }
            if (app.escape == EscapeIntent::ClosePlanPicker)
                app.planPopoverOpen = false;
            if (ownsPopovers)
                render_plan_popover(ctx, parent, app, planChip.ent(), *stripSession);
        } else if (ownsPopovers) {
            app.planPopoverOpen = false;
        }
        auto row = div(ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kInputH)})
                .with_margin(Margin{.top = pixels(6)})
                .with_padding(Padding{.right = pixels(composerGutter),
                                      .left = pixels(composerGutter)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(cname("composer_row")));

        const bool stopBeside = steerMode && !brake.refuses_input && hasText &&
                                !targetKickoff && app.client &&
                                app.client->supports_interrupt();
        const float inputRoom = paneW - (composerGutter * 2.0f) - sendW -
                                kSendGap - (stopBeside ? sendW + kSendGap : 0.0f);
        float inputW = inputRoom < 1.0f ? 1.0f : inputRoom;

        auto inputWrap = div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(inputW), pixels(kInputH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::Center)
                .with_margin(Margin{.right = pixels(kSendGap)})
                // An OUTLINE on the strip colour, not a filled pill: Puffin's
                // input interior is the window colour and only the 1px border
                // says where the field is.
                //
                // border_soft, not border. Puffin draws this one outline with
                // `mutedText.opacity(0.25)` and its full-strength `hairline`
                // only on the rule above, and the two are far enough apart to
                // measure: on the reference the rule is (57,57,70) and the
                // field's edge is (45,45,59). hanabi's `border` matches the
                // first and is 17 levels too bright for the second, which put
                // ~710px of wrong-coloured edge on four rows — the largest
                // single term left in this strip once the geometry lined up.
                .with_custom_background(theme::panel_bg())
                .with_border(theme::border_soft(), pixels(1.0f))
                .with_corner_radius(6.0f)
                .with_debug_name(cname("composer_input_wrap")));

        // text_area paints an opaque Theme::Usage::Secondary fill over its
        // rect and drops the caller's with_transparent_bg
        // (afterhours_gaps.md #262); point Secondary/Surface at the strip
        // colour so the field disappears into the outlined box instead of
        // painting a filled panel inside it.
        ctx.theme.secondary = theme::panel_bg();
        ctx.theme.surface = theme::panel_bg();
        ctx.theme.font = theme::text_primary();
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
        // Puffin's reads "Message Agentcloud… (↵)". The key hint is dropped:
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
            : targetKickoff       ? "Start a new conversation\xe2\x80\xa6"
            : phSteer            ? "Steer the running agent\xe2\x80\xa6"
                                 : "Message hanabi\xe2\x80\xa6";
        // The FIELD inside the box is 29px, not the box's 45. Not a style
        // choice: text_input derives its inner padding from the field height
        // (pad_w = h*0.35) and overwrites whatever with_padding the caller
        // passed, so the only way to ask for Puffin's 10px text inset is to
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
        // The PLACEHOLDER's ink, scoped by save/restore. text_input hardcodes
        // `field_label.explicit_text_color = ctx.theme.font_muted` (vendor
        // text_input/component.h:194) and offers no with_placeholder_color, so
        // the hint wears whatever the pane last left in font_muted --
        // `text_faint` (100,100,112). Puffin's is `mutedText` (140,140,166):
        // measured over the two frames' hint rows, the reference's ink peaks at
        // (141,141,165) and hanabi's at (94,94,106), the largest colour gap
        // left in the composer band. text_secondary (142,142,154) is the
        // nearest token and it is two units off Puffin's.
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
        // Agentcloud... (^)" against "Message hanabi..."), so brighter ink
        // lands on the reference's glyphs for the shared prefix and on bare
        // background after it. It is kept because it is the colour Puffin's
        // source names, not because of the 68px.
        //
        // NOTE this is the same swap that made the SIDEBAR FOOTER worse
        // (REFERENCE.md, "The sidebar footer's three buttons"): there Puffin's
        // 9pt SF Symbols never reach their own colour and hanabi's sprite blits
        // do, so matching the token overshoots. Here both apps' 13px body text
        // reaches full coverage -- the reference's own peak is (141,141,165)
        // against a (140,140,166) token -- so matching the token is right. The
        // rule is not "never match Puffin's token"; it is "measure what lands".
        const auto savedMuted = ctx.theme.font_muted;
        ctx.theme.font_muted = theme::text_secondary();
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
        auto composerEp = mk(inputWrap.ent(), 1);
        if (composerEp.first.get().has<afterhours::text_input::HasTextAreaState>()) {
            auto& st = composerEp.first.get().get<afterhours::text_input::HasTextAreaState>();
            edit_actions::apply_pending(static_cast<int>(composerEp.first.get().id), st,
                                        replyDraft, edit_actions::app_clipboard());
            if (st.text() != replyDraft) st.cursor_position = replyDraft.size();
        }
        auto inputRes = afterhours::ui::imm::text_area(
            ctx, composerEp, replyDraft,
            ComponentConfig{}
                .with_line_height(pixels(composer_line_h()))
                .with_max_lines(kComposerMaxRows)
                // Enter stays ARMED while a create runs, deliberately. The
                // router refuses it and SAYS SO (the reference's own sentence
                // for this state), which is better than a key that silently does
                // nothing -- and it keeps the refusal to one mechanism that a
                // script can actually reach and assert.
                .with_submit_on_enter(hanabi::enter_sends(
                    Settings::get().get_send_key(), hanabi::keys::cmd_down()))
                .with_size(ComponentSize{percent(1.0f), pixels(kFieldH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::INPUT * static_cast<float>(text_zoom()))
                .with_alignment(TextAlignment::Left)
                .with_corner_radius(7.0f)
                .with_debug_name(cname("composer_reply_input")));
        ctx.theme.font_muted = savedMuted;

        if (compactComposer) {
            const float compactY = (kInputH - 20.0f) * 0.5f;
            auto compactAttach = button(ctx, mk(inputWrap.ent(), 4),
                ComponentConfig{}
                    .with_label("+")
                    .with_size(ComponentSize{
                        pixels(hanabi::control::kComfortableHitTarget),
                        pixels(hanabi::control::kComfortableHitTarget)})
                    .with_absolute_position(inputW - 26.0f, compactY)
                    .with_custom_background(theme::panel_bg())
                    .with_border(theme::border_soft(), pixels(1.0f))
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_alignment(TextAlignment::Center)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(10.0f)
                    .with_debug_name(cname("composer_attach")));
            if (compactAttach) native_pick_attachments();
            if (uploadCancelable) {
                auto compactCancel = button(ctx, mk(inputWrap.ent(), 5),
                    ComponentConfig{}
                        .with_label("×")
                        .with_size(ComponentSize{
                        pixels(hanabi::control::kComfortableHitTarget),
                        pixels(hanabi::control::kComfortableHitTarget)})
                        .with_absolute_position(inputW - 50.0f, compactY)
                        .with_custom_background(theme::panel_bg())
                        .with_border(theme::border_soft(), pixels(1.0f))
                        .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_alignment(TextAlignment::Center)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(10.0f)
                        .with_debug_name(cname("composer_upload_cancel")));
                if (compactCancel) app.transfer->cancel.store(true);
            }
        }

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
                                       : rows > kComposerMaxRows ? kComposerMaxRows
                                                                 : rows;
        }

        const auto composerFieldId = focusable_field(inputRes.ent());
        composerIdsLast_[static_cast<size_t>(paneIndex)] = {static_cast<long long>(composerFieldId),
                                                            static_cast<long long>(inputRes.ent().id)};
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
        // kComposerHintH, not kFieldH, and the difference is 495 pixels of the
        // parity frame. The hint is centred in this box, so the box's height
        // is where its baseline comes from -- and kFieldH now carries the
        // widget's h720(4) padding, which resolves to 5.27 at the parity
        // window's 949 and 4.22 at the scripted suite's 760. Following it
        // would move the hint 1.3px down at one window size and not at
        // another, against a reference measured at neither. 29 is the one-row
        // field height in 720p reference units, which is the number this hint
        // has always been centred in and the only one that does not depend on
        // how tall the window is. The hint is only ever drawn on an EMPTY
        // draft, so one row is the only case.
        constexpr float kComposerHintH = 29.0f;
        if (replyDraft.empty()) {
            div(ctx, mk(inputWrap.ent(), 2),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(
                        ComponentSize{percent(1.0f), pixels(kComposerHintH)})
                    .with_absolute_position()
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(3)
                    .with_on_draw_fg([placeholder](RectangleType rect) {
                        const float px = theme::type::INPUT;
                        const float ty = rect.y + rect.height * 0.5f - px * 0.5f;
                        afterhours::draw_text(placeholder, rect.x + 10.0f, ty,
                                              px, theme::text_secondary());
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
        if (replyDraft != composerState.lastSlashDraft &&
            app.slashNoticePane == paneIndex)
            app.slashNotice.clear();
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
        }

        const std::vector<const hanabi::slash::Command*> slashRows =
            hanabi::slash::filter(replyDraft);
        // Saved templates follow the built-in verbs, the reference's order
        // (BUILT-IN, then TEMPLATES). One index runs over both lists.
        const std::vector<const hanabi::templates::Template*> templateRows =
            hanabi::templates::offered(replyDraft, Settings::get().get_templates());
        // `@` mentions share the menu (one list over one composer, one set of
        // keys), offered only when the draft is not a slash command.
        // Walked only when the draft (with an open `@`), the catalog or the
        // thread changes -- not every frame a query sits in the box.
        static const std::vector<hanabi::mention::Row> kNoMentions;
        const bool mentionAsked = slashRows.empty() && templateRows.empty() &&
                                  hanabi::mention::span_start(replyDraft).has_value();
        if (mentionAsked &&
            (mentionMemo_.draft != replyDraft ||
             mentionMemo_.revision != app.sessionCatalogRevision ||
             mentionMemo_.exclude != openId || mentionMemo_.webBase != app.webBaseUrl ||
             mentionMemo_.spacesRevision != app.spacesRevision)) {
            mentionMemo_.rows = hanabi::mention::rows(
                app.sessions, replyDraft, app.webBaseUrl, openId,
                [](const api::SessionSummary& s) { return model::is_archived(s); },
                app.spaces);
            mentionMemo_.spacesRevision = app.spacesRevision;
            mentionMemo_.draft = replyDraft;
            mentionMemo_.revision = app.sessionCatalogRevision;
            mentionMemo_.exclude = openId;
            mentionMemo_.webBase = app.webBaseUrl;
        }
        const std::vector<hanabi::mention::Row>& mentionRows =
            mentionAsked ? mentionMemo_.rows : kNoMentions;
        const int slashCount = static_cast<int>(slashRows.size() + templateRows.size() +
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
        app.mentionMenuOpen = slashOpen && !mentionRows.empty();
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
        // The queue hold follows what this composer has open (a thread switch
        // swaps the composer state, and with it the hold).
        app.queuedEditing[static_cast<std::size_t>(app.clamp_pane(paneIndex))] =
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
        model::retire_stale_arm(app.composerEscape, composerStateKey,
                                escapeIn.identity(), escapeIn.now_ms);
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
        // A refused /knot comes back to the composer it was typed in.
        if (!app.knotRestoreSessionId.empty() && app.knotRestoreSessionId == openId) {
            set_field(app.knotRestoreDraft);
            app.knotRestoreDraft.clear();
            app.knotRestoreSessionId.clear();
            app.knotError.clear();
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
            api::disk_cache::save_draft_state(
                model::persisted_reply_key(target.pane_index,
                                           target.draft_key),
                api::disk_cache::Draft{text, targetState.attachments});
            if (target == composerTarget) set_field(text);
        };
        if (app.serverDrafts.picked && app.serverDrafts.pane == paneIndex) {
            set_target_field(composerTarget, *app.serverDrafts.picked);
            app.serverDrafts.picked.reset();
        }

        const auto run_slash = [&](const hanabi::slash::Parsed& p,
                                   const std::string& typed,
                                   const api::OutgoingTarget& target,
                                   const api::OutgoingMessage* captured) {
            const hanabi::slash::Command* cmd = hanabi::slash::find(p.verb);
            // A saved template: its text goes in the box, nothing is sent.
            // Typed in full and Entered, it is the same act as picking it.
            if (cmd == nullptr && p.args.empty()) {
                if (const auto* tpl = hanabi::templates::find(
                        p.verb, Settings::get().get_templates())) {
                    app.slashNotice.clear();
                    set_target_field(target, tpl->text);
                    return;
                }
            }
            if (cmd == nullptr) {
                app.slashNotice = "/" + p.verb + " is not a command";
                app.slashNoticePane = target.pane_index;
                set_target_field(target, typed);
                return;
            }
            // /model and /effort open the ONE panel (the reference's: effort
            // is a section of the model panel), owned by the pane that typed.
            if (cmd->name == "model" || cmd->name == "effort") {
                app.modelPopoverOpen = true;
                app.composerPopoverPane = target.pane_index;
                app.slashNotice.clear();
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "sensitive-experimental") {
                // The reference's verb (kt-57m3): on New Thread it starts a
                // thread born Sensitive with the typed first message. Inside
                // a thread the switch is a server control-mode change this
                // client has no call for, so it says so and points at the
                // start instead of pretending to switch.
                if (p.args.empty()) {
                    app.slashNotice = "Usage: /sensitive-experimental <first message>";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (!target.session_id.empty()) {
                    app.slashNotice =
                        "This thread can't be switched to sensitive mode from here. "
                        "Start a new thread in sensitive mode instead.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (app.sensitiveGate != AppComponent::Gate::Admitted) {
                    app.slashNotice =
                        "Starting a thread in sensitive mode needs the sensitive-mode rollout.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (app.kickoffPending) {
                    app.slashNotice = "Still starting this conversation.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                api::OutgoingMessage message =
                    captured != nullptr ? *captured
                                        : snapshot_composer_message(app, p.args, target);
                message.text = p.args;
                remember_composer_snapshot(message);
                consume_composer_snapshot(message);
                app.newThreadBornSensitive = true;
                app.newThreadSensitiveAsk = false;
                app.request_kickoff(std::move(message));
                app.slashNotice.clear();
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "knot") {
                if (p.args.empty()) {
                    app.slashNotice = "Type what needs doing after /knot.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (target.session_id.empty()) {
                    app.slashNotice = "Open a thread to link the knot to, or file it from the web.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (app.knotPending || !app.requestKnotText.empty()) {
                    app.slashNotice = "A knot is already being filed.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                // Filed as the person at the keyboard, linked to this thread
                // (knots_system.h); nothing is sent to the agent.
                app.requestKnotText = p.args;
                app.requestKnotSession = target.session_id;
                app.requestKnotPane = target.pane_index;
                app.slashNotice = "Filing the knot\xe2\x80\xa6";
                app.slashNoticePane = target.pane_index;
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "fork") {
                // The reference's /fork: a plain server-side fork with no
                // seeded prompt -- the sidebar Fork action's exact request
                // (requestForkMessage stays empty, so the loader calls
                // Client::fork_session). /btw <question> is the spelling
                // that seeds the fork with a prompt.
                if (!p.args.empty()) {
                    app.slashNotice = "Type just /fork, or /btw <question> to fork with a prompt.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (target.session_id.empty()) {
                    app.slashNotice = "Open a thread to fork.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (!app.client || !app.client->supports_fork()) {
                    app.slashNotice = "This backend does not support forks.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (app.forkPending || !app.requestForkSourceId.empty()) {
                    app.slashNotice = "A fork is already being created.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                app.requestForkSourceId = target.session_id;
                app.requestForkMessage.reset();
                app.requestForkTitle.clear();
                app.requestForkPane = target.pane_index;
                app.slashNotice = "Forking\xe2\x80\xa6";
                app.slashNoticePane = target.pane_index;
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "btw") {
                if (p.args.empty()) {
                    app.slashNotice = "Type a question after /btw.";
                app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (target.session_id.empty()) {
                    app.slashNotice =
                        "Open a writable session before using /btw.";
                    set_target_field(target, typed);
                    return;
                }
                if (!app.client || !app.client->supports_fork()) {
                    app.slashNotice =
                        "This backend does not support BTW forks.";
                    set_target_field(target, typed);
                    return;
                }
                if (app.forkPending || !app.requestForkSourceId.empty()) {
                    app.slashNotice = "A fork is already being created.";
                app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                api::OutgoingMessage message =
                    captured != nullptr
                        ? *captured
                        : snapshot_composer_message(app, p.args, target);
                message.text = p.args;
                remember_composer_snapshot(message);
                consume_composer_snapshot(message);
                app.requestForkSourceId = target.session_id;
                app.requestForkMessage = std::move(message);
                app.requestForkTitle = hanabi::slash::btw_title(p.args);
                app.requestForkPane = target.pane_index;
                app.forkRestoreDraft = typed;
                app.forkRestoreSessionId = target.session_id;
                app.slashNotice = "Creating BTW fork\xe2\x80\xa6";
                app.slashNoticePane = target.pane_index;
                set_target_field(target, "");
                return;
            }
            if (!cmd->runnable) {
                app.slashNotice =
                    "/" + std::string(cmd->name) + " \xe2\x80\x94 " +
                    std::string(cmd->unwired);
                set_target_field(target, typed);
                return;
            }
            if (cmd->name == "title") {
                if (p.args.empty()) {
                    app.slashNotice = "Type the new name after /title.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (target.session_id.empty()) {
                    app.slashNotice = "Open a thread to rename.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (!app.client || !app.client->supports_rename()) {
                    app.slashNotice = "This backend cannot rename a conversation.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (app.renamePending || !app.requestRenameId.empty()) {
                    app.slashNotice = "A rename is already in flight.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                app.requestRenameId = target.session_id;
                app.requestRenameTitle = p.args;
                app.requestRenamePane = target.pane_index;
                app.renamePending = true;
                app.slashNotice = "Renaming\xe2\x80\xa6";
                app.slashNoticePane = target.pane_index;
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "draft") {
                if (!app.client || !app.client->supports_web_routes()) {
                    app.slashNotice = "This backend keeps no saved drafts.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                auto& sd = app.serverDrafts;
                sd.open = true;
                sd.pane = target.pane_index;
                sd.rows.clear();
                sd.note.clear();
                if (!sd.future.valid()) {
                    sd.pending = true;
                    std::shared_ptr<api::Client> c = app.client;
                    sd.future = std::async(std::launch::async,
                                           [c] { return c->web_call("GET", api::drafts::kPath, ""); });
                }
                app.slashNotice.clear();
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "autocompact") {
                Pane& owner = app.panes[static_cast<std::size_t>(target.pane_index)];
                const bool onSession = !target.session_id.empty() && owner.openSession &&
                                       owner.openSession->summary.id == target.session_id;
                if (p.args.empty()) {
                    app.slashNotice =
                        onSession ? hanabi::slash_extras::session_autocompact_notice(
                                        owner.openSession->model.autocompact_pct,
                                        Settings::get().get_account_autocompact())
                                  : hanabi::slash_extras::autocompact_notice(
                                        owner.nextAutocompactPct, Settings::get().get_account_autocompact());
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, "");
                    return;
                }
                const hanabi::slash_extras::AutocompactArg a = hanabi::slash_extras::parse_autocompact(p.args);
                if (!a.ok) {
                    app.slashNotice = a.why;
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (onSession) {
                    if (app.requestSessionOptions || app.tuningFuture.valid()) {
                        app.slashNotice = "Waiting for the server to confirm the last change.";
                        app.slashNoticePane = target.pane_index;
                        set_target_field(target, typed);
                        return;
                    }
                    app.requestSessionOptions = AppComponent::SessionOptionsAsk{
                        target.session_id, target.pane_index,
                        a.pct == 0 ? api::SessionOptionsPatch::unset_autocompact()
                                   : api::SessionOptionsPatch::set_autocompact(a.pct)};
                    app.slashNotice = a.pct == 0 ? std::string("Compaction boundary: back to the default\xe2\x80\xa6")
                                                 : "Compaction boundary: " + std::to_string(a.pct) + "%\xe2\x80\xa6";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, "");
                    return;
                }
                owner.nextAutocompactPct = a.pct;
                app.slashNotice = a.pct == 0 ? std::string("The next new thread compacts on Auto.")
                                             : hanabi::slash_extras::autocompact_notice(a.pct, 0);
                app.slashNoticePane = target.pane_index;
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "queue") {
                if (p.args.empty()) {
                    app.slashNotice = "Type the message to queue after /queue.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                if (target.session_id.empty()) {
                    app.slashNotice = "Open a thread to queue a message for.";
                    app.slashNoticePane = target.pane_index;
                    set_target_field(target, typed);
                    return;
                }
                api::OutgoingMessage message =
                    captured != nullptr ? *captured
                                        : snapshot_composer_message(app, p.args, target);
                message.text = p.args;
                remember_composer_snapshot(message);
                consume_composer_snapshot(message);
                const bool busy = app.sending_for(target.session_id) ||
                                  app.should_steer(target);
                if (busy) {
                    api::disk_cache::outbox_add(target.session_id, message);
                    app.enqueue_send(target.session_id, std::move(message));
                    app.slashNotice =
                        std::to_string(app.pending_send_count(target.session_id)) + " queued";
                } else {
                    if (app.client && app.client->supports_stream())
                        app.requestStream = std::move(message);
                    else
                        app.requestSend = std::move(message);
                    app.slashNotice = "Sent";
                }
                app.slashNoticePane = target.pane_index;
                set_target_field(target, "");
                return;
            }
            if (cmd->name == "new") {
                // The same surface every other entry point opens, carrying
                // whatever was typed after the verb. It used to throw the
                // argument away and raise a second composer.
                app.requestNewThread = true;
                if (!p.args.empty()) app.welcomeSeed = p.args;
                app.slashNotice.clear();
                set_target_field(target, "");
            }
        };

        // Choosing a row: a verb that wants an argument completes into the
        // field so it can be typed; one that does not runs immediately.
        const auto choose_slash = [&](int index) {
            if (index < 0 || index >= slashCount) return;
            const int beforeMentions =
                static_cast<int>(slashRows.size() + templateRows.size());
            if (index >= beforeMentions) {
                // A thread: its web URL replaces the `@query`, and the menu
                // is done -- a finished mention wants nothing typed after it.
                const auto& row =
                    mentionRows[static_cast<std::size_t>(index - beforeMentions)];
                set_field(hanabi::mention::completed(
                    replyDraft, row.space ? hanabi::mention::space_reference(row.id)
                                          : hanabi::mention::link_for(app.webBaseUrl, row.id)));
                app.slashDismissedFor = replyDraft;
                app.slashMenuOpen = false;
                app.mentionMenuOpen = false;
                slashOpen = false;
                refocus_field();
                return;
            }
            if (index >= static_cast<int>(slashRows.size())) {
                const auto& tpl =
                    *templateRows[static_cast<std::size_t>(index) - slashRows.size()];
                set_field(tpl.text);
                app.slashNotice.clear();
                app.slashDismissedFor = replyDraft;
                app.slashMenuOpen = false;
                slashOpen = false;
                refocus_field();
                return;
            }
            const hanabi::slash::Command& cmd = *slashRows[index];
            if (cmd.arg.empty()) {
                hanabi::slash::Parsed p;
                p.matched = true;
                p.verb = std::string(cmd.name);
                p.known = true;
                run_slash(p, hanabi::slash::completion(cmd), composerTarget,
                          nullptr);
            } else {
                set_field(hanabi::slash::completion(cmd));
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
            // QUEUED FIRST (the reference's queued edit): Up from the draft
            // lands on the newest queued (not yet sent) message, then older
            // ones; Return there rewrites it in place (the router), and while
            // it is open the thread's queue holds. Down past the newest goes
            // back to the draft. A draft with files staged cannot step onto
            // one -- the files have nowhere to go -- and says so.
            const auto queuedHere = targetKickoff ? std::vector<const AppComponent::PendingSend*>{}
                                                  : app.queued_for(openId);
            std::size_t editingAt = queuedHere.size();
            for (std::size_t q = 0; q < queuedHere.size(); ++q)
                if (queuedHere[q]->qid == history.editingQueued) editingAt = q;
            if (history.editingQueued != 0 && editingAt == queuedHere.size())
                history.editingQueued = 0;  // it left the queue
            bool walked = false;
            if (walkBack && history.walkIndex == 0 && !queuedHere.empty()) {
                if (history.editingQueued == 0) {
                    if (!history.attachments.empty()) {
                        app.composerRestore.target = composerTarget;
                        app.composerRestore.notice =
                            "Stash the draft's attachments before editing a queued message.";
                        app.composerRestore.offerRetry = false;
                        app.composerRestore.adopted = false;
                        walked = true;
                    } else {
                        history.stashedDraft = typed;
                        history.editingQueued = queuedHere.back()->qid;
                        recall(queuedHere.back()->message.text);
                        walked = true;
                    }
                } else if (editingAt > 0) {
                    history.editingQueued = queuedHere[editingAt - 1]->qid;
                    recall(queuedHere[editingAt - 1]->message.text);
                    walked = true;
                } else {
                    // Past the oldest queued: into what was sent.
                    history.editingQueued = 0;
                }
            } else if (walkForward && history.editingQueued != 0) {
                if (editingAt + 1 < queuedHere.size()) {
                    history.editingQueued = queuedHere[editingAt + 1]->qid;
                    recall(queuedHere[editingAt + 1]->message.text);
                } else {
                    history.editingQueued = 0;
                    recall(history.stashedDraft);
                }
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
        // button (Gabe: "HOW DO I SEND A MESSAGE"). Attach a listener whose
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
                    if (text.empty()) return;
                    AppComponent::ComposerSubmission submitted;
                    submitted.message = snapshot_composer_message(
                        *appPtr, std::move(text),
                        appPtr->composer_target_for(paneIndex));
                    submitted.withCmd = hanabi::keys::cmd_down();
                    if (Settings::get().get_send_chords() &&
                        hanabi::send_chords::classify(hanabi::keys::cmd_or_ctrl_down(),
                                                      hanabi::keys::option_down()) ==
                            hanabi::send_chords::Chord::QueueThisOne)
                        submitted.chord = AppComponent::SendChord::QueueThisOne;
                    if (std::getenv("HANABI_DUMP"))
                        std::fprintf(stderr,
                                "composer submit: chords=%d cmd=%d ctrl=%d opt=%d shift=%d chord=%d\n",
                                Settings::get().get_send_chords() ? 1 : 0,
                                hanabi::keys::cmd_down() ? 1 : 0, hanabi::keys::ctrl_down() ? 1 : 0,
                                hanabi::keys::option_down() ? 1 : 0, hanabi::keys::shift_down() ? 1 : 0,
                                static_cast<int>(submitted.chord));
                    appPtr->composerSubmit = std::move(submitted);
                });
        }

        // Send affordance. Enabled (clickable) when the backend supports
        // replies and the draft has text; otherwise disabled-styled.
        //
        // Puffin's is a 19px CIRCLE with an up-arrow and no word on it, so
        // that is the shape here: a square button with a 9.5px corner radius
        // and the arrow DRAWN (Roboto has no U+2191 and a missing codepoint
        // paints nothing — gap #48; see hanabi::glyph::arrow_up).
        //
        // STEER IS A MARK, NOT A WORD (Gabe: "the steer button should be an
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
        const bool showsStop = steerIcon && !hasText && !targetKickoff &&
                               app.client && app.client->supports_interrupt();
        const bool stopping = app.interruptPending;
        if (stopBeside) {
            auto stopBtn = button(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label("")
                    .with_size(ComponentSize{pixels(sendW), pixels(sendH)})
                    .with_margin(Margin{.right = pixels(kSendGap)})
                    .with_custom_background(theme::text_primary())
                    .with_custom_hover_bg(theme::text_secondary())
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
            sendEnabled ? theme::highlight_fill()
            : showsStop ? theme::text_primary()
                        : theme::round_icon_disabled_on(theme::panel_bg());
        auto send = button(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(sendLabel)
                .with_size(ComponentSize{pixels(sendW), pixels(sendH)})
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
                        sendEnabled ? theme::on_accent()
                        : showsStop ? theme::window_bg()
                                    : theme::round_icon_disabled_glyph_on(
                                          theme::round_icon_disabled_on(
                                              theme::panel_bg()));
                    if ((sending && !sendEnabled) || stopping) {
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
            if (hanabi::slash::is_command_text(replyDraft)) {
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
                remember_composer_snapshot(message);
                consume_composer_snapshot(message);
                if (targetKickoff)
                    app.request_kickoff(std::move(message));
                else if (canStream)
                    app.requestStream = std::move(message);
                else
                    app.requestSend = std::move(message);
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
        if (app.escape == EscapeIntent::CloseDraftsPicker) app.serverDrafts.open = false;
        if (app.serverDrafts.open && app.serverDrafts.pane == paneIndex && absX >= 0.0f && absY >= 0.0f)
            render_drafts_menu(ctx, parent, app, absX, absY, inputW, composerGutter);
        if (slashOpen && absX >= 0.0f && absY >= 0.0f) {
            constexpr float kRowH = hanabi::surface::kMenuRowH;
            const float menuH = kRowH * static_cast<float>(slashCount) + 8.0f;
            auto menuConfig = hanabi::surface::menu(inputW, menuH, 7);
            menuConfig.with_absolute_position()
                .with_translate(absX + composerGutter, absY - menuH - 6.0f)
                .with_debug_name("slash_menu");
            auto menu = div(ctx, mk(parent, 3100), menuConfig);
            for (size_t i = 0; i < slashRows.size(); ++i) {
                const hanabi::slash::Command& c = *slashRows[i];
                std::string command = "/" + std::string(c.name);
                if (!c.arg.empty()) command += " " + std::string(c.arg);
                const bool selected = static_cast<int>(i) ==
                                      app.slashMenuIndex;
                auto row = button(
                    ctx, mk(menu.ent(), static_cast<int>(i)),
                    hanabi::surface::option_row(inputW - 8.0f, kRowH,
                                                selected, 8)
                        .with_label(" ")
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_debug_name("slash_item_" + std::to_string(i)));
                const auto slot = hanabi::slash_row::budget(
                    inputW - 8.0f, c.runnable);
                div(ctx, mk(row.ent(), 1),
                    ComponentConfig{}
                        .with_label(command)
                        .with_size(ComponentSize{pixels(slot.command),
                                                 pixels(20)})
                        .with_margin(Margin{.left = pixels(
                                         hanabi::slash_row::kPad)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("slash_command_" +
                                         std::to_string(i)));
                if (slot.blurb > 0.0f)
                    div(ctx, mk(row.ent(), 2),
                        ComponentConfig{}
                            .with_label(std::string(c.blurb))
                            .with_size(ComponentSize{pixels(slot.blurb),
                                                     pixels(20)})
                            .with_transparent_bg()
                            .with_custom_text_color(theme::text_secondary())
                            .with_font_size(theme::type::SM)
                            .with_alignment(TextAlignment::Left)
                            .with_text_overflow(TextOverflow::Ellipsis)
                            .with_debug_name("slash_blurb_" +
                                             std::to_string(i)));
                if (slot.status > 0.0f)
                    div(ctx, mk(row.ent(), 3),
                        ComponentConfig{}
                            .with_label(hanabi::slash_row::status_label(
                                slot.status))
                            .with_size(ComponentSize{pixels(slot.status),
                                                     pixels(20)})
                            .with_transparent_bg()
                            .with_custom_text_color(theme::text_faint())
                            .with_font_size(theme::type::MICRO)
                            .with_alignment(TextAlignment::Right)
                            .with_text_overflow(TextOverflow::Ellipsis)
                            .with_debug_name("slash_unavailable_" +
                                             std::to_string(i)));
                if (row) choose_slash(static_cast<int>(i));
            }
            // The TEMPLATES rows: "/name", the text's first line, and the
            // word "Template" where a built-in verb would say it is
            // unavailable, so the two kinds read apart without a header row.
            for (size_t k = 0; k < templateRows.size(); ++k) {
                const auto& tpl = *templateRows[k];
                const size_t i = slashRows.size() + k;
                const bool selected = static_cast<int>(i) == app.slashMenuIndex;
                auto row = button(
                    ctx, mk(menu.ent(), static_cast<int>(i)),
                    hanabi::surface::option_row(inputW - 8.0f, kRowH, selected, 8)
                        .with_label(" ")
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_debug_name("slash_item_" + std::to_string(i)));
                const auto slot = hanabi::slash_row::budget(inputW - 8.0f, false);
                div(ctx, mk(row.ent(), 1),
                    ComponentConfig{}
                        .with_label("/" + tpl.name)
                        .with_size(ComponentSize{pixels(slot.command), pixels(20)})
                        .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_debug_name("slash_template_" + tpl.name));
                if (slot.blurb > 0.0f)
                    div(ctx, mk(row.ent(), 2),
                        ComponentConfig{}
                            .with_label(hanabi::templates::first_line(tpl.text))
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
                            .with_label(slot.status >= hanabi::slash_row::kStatusW
                                            ? "Template"
                                            : "tpl")
                            .with_size(ComponentSize{pixels(slot.status), pixels(20)})
                            .with_transparent_bg()
                            .with_custom_text_color(theme::text_faint())
                            .with_font_size(theme::type::MICRO)
                            .with_alignment(TextAlignment::Right)
                            .with_text_overflow(TextOverflow::Ellipsis)
                            .with_debug_name("slash_template_tag_" + std::to_string(i)));
                if (row) choose_slash(static_cast<int>(i));
            }
            // The THREAD rows: the name, and on the right what tells two
            // names apart -- Archived, the age, a check when this draft
            // already points there.
            for (size_t k = 0; k < mentionRows.size(); ++k) {
                const auto& m = mentionRows[k];
                const size_t i = slashRows.size() + templateRows.size() + k;
                const bool selected = static_cast<int>(i) == app.slashMenuIndex;
                auto row = button(
                    ctx, mk(menu.ent(), static_cast<int>(i)),
                    hanabi::surface::option_row(inputW - 8.0f, kRowH, selected, 8)
                        .with_label(" ")
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_debug_name("mention_item_" + std::to_string(k)));
                std::string tail;
                if (m.space) tail += "Space";
                if (m.archived) tail += "Archived  ";
                if (!m.space) tail += fmtutil::relative_time(m.updated_at);
                if (m.alreadyNamed) tail += "  \xe2\x9c\x93";
                constexpr float kTailW = 120.0f;
                // The slash rows' own budget: the row's inset and left pad
                // come off first, then the tail, the title takes the rest.
                const float titleW = std::max(
                    40.0f, inputW - 8.0f - hanabi::slash_row::kRowInset -
                               hanabi::slash_row::kPad - kTailW);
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
        }
        if (inputRes.ent().has<afterhours::text_input::HasTextAreaState>())
            replyDraft = inputRes.ent()
                             .get<afterhours::text_input::HasTextAreaState>()
                             .text();
        if (!draftKey.empty() &&
            (replyDraft != composerState.persistedReplyDraft ||
             composerState.attachments != composerState.persistedAttachments)) {
            api::disk_cache::save_draft_state(
                persistedDraftKey,
                api::disk_cache::Draft{replyDraft, composerState.attachments});
            composerState.persistedReplyDraft = replyDraft;
            composerState.persistedAttachments = composerState.attachments;
        }
        composerState.lastSlashDraft = replyDraft;

    }

    // A rough size for the open conversation, in tokens, for a backend that
    // reports no count of its own. Counts the characters the thread actually
    // carries — message bodies plus captured tool output — and divides by four,
    // the usual English rule of thumb. Deliberately approximate and labelled
    // "~": an exact count needs the tokenizer the model uses, which is the
    // backend's to know, and a wrong precise number is worse than an honest
    // estimate.
    static int64_t estimated_tokens(const api::Session& s) {
        size_t chars = 0;
        for (const auto& m : s.messages) {
            chars += m.text.size();
            chars += m.tool_result.size();
        }
        return static_cast<int64_t>(chars / 4);
    }

    static const char* role_label(api::Role r) {
        switch (r) {
            case api::Role::User: return "You";
            case api::Role::Assistant: return "Assistant";
            case api::Role::System: return "System";
            case api::Role::Tool: return "Tool";
        }
        return "";
    }
    static theme::Color role_color(api::Role r) {
        switch (r) {
            case api::Role::User: return theme::role_user();
            case api::Role::Assistant: return theme::role_assistant();
            case api::Role::System: return theme::role_system();
            case api::Role::Tool: return theme::role_tool();
        }
        return theme::text_secondary();
    }
    // The user's avatar: a filled circle with their initial. Drawn, not a
    // rounded box — see the note at the call site.
    static void draw_user_avatar(RectangleType rc) {
        const float cx = rc.x + rc.width * 0.5f;
        const float cy = rc.y + rc.height * 0.5f;
        afterhours::draw_circle(static_cast<int>(cx), static_cast<int>(cy),
                                rc.width * 0.5f, theme::bubble_user_bg());
        static const std::string initial = [] {
            const char* u = std::getenv("USER");
            char c = (u != nullptr && *u != '\0')
                         ? static_cast<char>(std::toupper(*u))
                         : 'Y';
            return std::string(1, c);
        }();
        const float fp = 11.0f;
        afterhours::draw_text(initial.c_str(),
                              cx - theme::text_px(initial, fp) * 0.5f,
                              cy - fp * 0.6f, fp, theme::text_primary());
    }

    static theme::Color bubble_bg(api::Role r) {
        switch (r) {
            case api::Role::User: return theme::bubble_user_bg();
            case api::Role::Assistant: return theme::bubble_assistant_bg();
            // Tool activity reads as a distinct, subtler surface than the
            // conversational bubbles: a faint accent-over-panel tint (mirrors
            // the mock's monospace-ish "Tool · shell … · lint clean" block).
            // theme::over pre-blends the low-alpha tint over the pane surface
            // into an opaque color (afterhours gap #13 workaround).
            case api::Role::Tool:
                return theme::over(theme::accent_soft(), theme::panel_bg());
            default: return theme::bubble_other_bg();
        }
    }

    // Text-metrics model for height/line estimation. Calibrated against the
    // real rendered font (FontSize::Medium ~13-14px): the proportional UI face
    // averages ~6.2px/glyph and wraps at ~15px line pitch. The old 8px/18px
    // model massively OVER-estimated — a body box came out ~2x its text, so the
    // wrapped text rendered bottom-aligned inside a tall empty box (a big gap
    // above every assistant turn). Keeping all three helpers on one model so
    // box height, line count, and truncation stay consistent.
    // Line counting used to divide by a fudged average glyph width, calibrated
    // to over-estimate so a box never clipped. Two things were wrong with it:
    // it guessed where afterhours would break a line, and the constant was
    // tuned for ONE font while hanabi lets the reader pick another.
    //
    // afterhours exposes its own wrapper now (ui::wrap_text), so the count is
    // measured with the same function and the same font the renderer draws
    // with -- they agree by construction rather than by calibration.
    static constexpr float kLinePitchPt = 16.0f;  // px per wrapped line
    // The pitch of ONE line at the current zoom: Line spacing never makes a
    // line taller. Over 100% the extra room goes between the lines of a
    // message (line_gap / prose_h), so a one-line bubble keeps its 100%
    // height and the gaps above and below the text stay what they are at
    // 100% (the reference's D123401189 / D123401190).
    static float prose_inset_x() {
        return afterhours::ui::imm::ThemeDefaults::get().theme.text_inset.x;
    }
    static float line_pitch() {
        return std::round(kLinePitchPt * static_cast<float>(text_zoom() * side_pitch_factor()));
    }
    // The room between two lines of a message at the current Line spacing,
    // sized from the line it opens (MessageLineSpacing.points, D123401188).
    static float line_gap() {
        return hanabi::line_spacing::gap_px(line_pitch(), Settings::get().get_line_spacing());
    }
    // `lines` lines of message prose: each at line_pitch(), line_gap() between.
    static float prose_h(int lines) {
        return hanabi::line_spacing::block_px(lines, line_pitch(), Settings::get().get_line_spacing());
    }
    // Blank-line (paragraph / list-item gap) height. This is the vertical space
    // between paragraphs and numbered-list items in an assistant turn. Was
    // kLinePitch*0.5 (8px) which stacked into a loose, airy feed vs navi web's
    // tighter spacing (Gabe: "the whitespace is still way too high"). 5px reads
    // as a clear paragraph break without the big gap. ONE constant so the
    // measure + render paths can never drift.
    static constexpr float kBlankPitch = theme::type_scale::transcript::kParagraphSpacing;
    // The width afterhours actually wraps within: the label rect less the
    // horizontal inset the renderer applies. (Not wrap_width() above -- that
    // one is the pane's width, a different question.)
    static float text_wrap_width(float widthPx) {
        const float w = widthPx - 2.0f * afterhours::ui::kTextInset;
        return w < 24.0f ? 24.0f : w;
    }

    // Real wrapped lines for `text` at `widthPx`, via afterhours' own wrapper.
    // `fontPx` is a parameter because a run set larger than the body — a
    // markdown heading — breaks at a different word than the same string at
    // body size, and measuring it at BODY would under-count its lines.
    static std::vector<std::string> wrapped_lines(
        const std::string& text, float widthPx,
        float fontPx = theme::type::BODY) {
        hanabi::prof::Scope _p("text.wrap_text");
        hanabi::prof::tick("text.wrap_bytes", text.size());
        return afterhours::ui::wrap_text(text, text_wrap_width(widthPx),
                                         afterhours::ui::UIComponent::DEFAULT_FONT,
                                         fontPx);
    }

    // Estimated WRAPPED line count of `text` at `widthPx`. Used to decide
    // whether a body is long enough to fold.
    static int count_lines(const std::string& text, float widthPx,
                           float fontPx = theme::type::BODY) {
        // wrap_text honours hard newlines itself, so a blank line still counts
        // as a line the way the old hand-rolled split did.
        //
        // This used to be `wrapped_lines(...).size()` -- build every line as a
        // std::string, put them in a vector, take the size, drop the lot. The
        // counter in src/util/wrap_count.h answers the same question over byte
        // offsets, through the SAME measure function afterhours' wrapper uses,
        // so the two cannot disagree about where a line breaks (and
        // tests/unit/test_wrap_count.cpp checks that differentially against
        // the vendored wrapper itself). afterhours_gaps.md #135.
        //
        // In front of it, a memo -- because the transcript's RENDER pass asks
        // this question about every visible paragraph on every frame, and the
        // answer cannot change unless the text or the width does. The measure
        // pass has had a memo since the transcript work; the render pass never
        // did, and it is where 61.7 of the 61.8 wraps per idle frame came
        // from. Keyed on the whole argument tuple of a pure function, so it
        // cannot go stale: a changed body is a different key, not an invalid
        // entry, and there is nothing to invalidate on a resize or a theme
        // change.
        //
        // kLineCountEntries is the bound, and it is an LRU eviction rather
        // than a clear (see src/util/text_cache.h). Measured with the
        // transcript being scrolled: 128 entries held at 120 messages, 488 at
        // 480, and at 1,200 messages the cap engages and holds -- 512 entries,
        // 99.2% hit, 1.4 recomputes a frame. So 512 is the number where a
        // thread longer than any real one starts paying, and what it pays is
        // one recompute per evicted paragraph rather than a cold screen.
        //
        // Each entry also keeps the WRAP WIDTHS its count holds at
        // (FitInterval, src/util/wrap_count.h), recorded off the probes that
        // produced it. measured() collects those over every count it asks
        // for while building one message, so a memo hit here still tells it
        // where the answer stops being good -- a hit that said only "N" would
        // leave that collector blind and the message unable to travel.
        struct LineCount {
            int lines = 1;
            hanabi::text::FitInterval holds;
        };
        constexpr std::size_t kLineCountEntries = 512;
        static hanabi::text::TextKeyCache<LineCount> memo(kLineCountEntries);
        if (const LineCount* hit = memo.find(text, widthPx, fontPx)) {
            hanabi::prof::tick("cache.lines_hit");
            if (hanabi::text::FitInterval* sink = fit_interval_sink())
                sink->merge(hit->holds);
            return hit->lines;
        }
        hanabi::prof::tick("cache.lines_miss");
        hanabi::prof::Scope _p("text.count_lines");
        hanabi::prof::tick("text.count_bytes", text.size());
        LineCount out;
        const int lines = hanabi::text::wrapped_line_count(
            text, text_wrap_width(widthPx),
            [fontPx](const std::string& s) {
                return afterhours::ui::measure_text_line(
                           s, afterhours::ui::UIComponent::DEFAULT_FONT, fontPx)
                    .x;
            },
            &out.holds);
        out.lines = lines < 1 ? 1 : lines;
        if (hanabi::text::FitInterval* sink = fit_interval_sink())
            sink->merge(out.holds);
        memo.put(text, widthPx, fontPx, out);
        hanabi::prof::gauge("cache.lines_entries", memo.size());
        return out.lines;
    }

    // Where count_lines reports the widths each answer holds at, while
    // measured() is building one message's render. Null when nobody is
    // collecting. Main-thread state, like every memo around it; the
    // ScopedFitSink below arms it and restores what it found.
    static hanabi::text::FitInterval*& fit_interval_sink() {
        static hanabi::text::FitInterval* sink = nullptr;
        return sink;
    }
    struct ScopedFitSink {
        hanabi::text::FitInterval* prev;
        explicit ScopedFitSink(hanabi::text::FitInterval* s)
            : prev(fit_interval_sink()) {
            fit_interval_sink() = s;
        }
        ~ScopedFitSink() { fit_interval_sink() = prev; }
        ScopedFitSink(const ScopedFitSink&) = delete;
        ScopedFitSink& operator=(const ScopedFitSink&) = delete;
    };

    // Return the first `maxLines` WRAPPED lines of `text` (approx: we cut on
    // newline boundaries and, within a long unbroken line, on perLine chars).
    // Used to render a folded preview of a very long message so a huge paste
    // doesn't build thousands of glyph quads (RAM) or dominate the pane.
    static std::string first_n_lines(const std::string& text, float widthPx,
                                     int maxLines) {
        std::string out;
        int used = 0;
        size_t start = 0;
        while (start <= text.size() && used < maxLines) {
            size_t nl = text.find('\n', start);
            size_t end = (nl == std::string::npos) ? text.size() : nl;
            std::string seg = text.substr(start, end - start);
            // Real wrapped extent of this segment, not a length/width guess.
            int segLines = seg.empty() ? 1 : count_lines(seg, widthPx);
            if (used + segLines > maxLines) {
                int allow = maxLines - used;
                // Keep the first `allow` measured lines of this segment rather
                // than guessing a character count for them.
                const std::vector<std::string> wl = wrapped_lines(seg, widthPx);
                if (static_cast<int>(wl.size()) > allow) {
                    std::string cut;
                    for (int i = 0; i < allow; ++i) {
                        if (i) cut += " ";
                        cut += wl[static_cast<size_t>(i)];
                    }
                    seg = cut;
                }
                out += seg;
                used = maxLines;
                break;
            }
            if (!out.empty()) out += "\n";
            out += seg;
            used += segLines;
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return out;
    }

    // ---- Shared transcript layout constants (denser doc-feed) --------------
    // SINGLE source of truth for the vertical rhythm, used by BOTH the
    // height/measure pass (virtualization) and the render methods so a spacer
    // div's height always matches what its item would take. Tightened from the
    // old loose feed (~18-24px turn gaps → ~100px dead space) to a dense ~10px
    // rhythm matching the Navi web chat.
    static constexpr int kFoldLines = 40;
    // The air around a turn. Puffin's transcript spends 24pt between two
    // messages and says so twice: `bubbleBreathing = 9` padded above and below
    // every row, plus the `LazyVStack`'s `itemSpacing = 6` between them
    // (`AgentcloudTranscriptView`), and its own comment — "the air belongs to
    // the conversation, not to the stack: two messages sit 24pt apart while
    // the machinery between them stays tight". hanabi has no stack spacing, so
    // the 24 is carried by the two margins alone: 10 below a turn and 14 above
    // the next one (kTurnGapTop + the 8 an assistant turn adds; a user turn
    // adds 10 and so breathes 2px more, which is hanabi's own asymmetry and
    // predates this).
    //
    // It used to be 4 + 14, with a 24px hover row reserved under every message
    // making up the difference and then some — 43px of real air against
    // Puffin's 24. The row is an overlay now (see message_actions), so the air
    // has to be stated rather than left over.
    static constexpr float kTurnGapTop = 6.0f;
    static constexpr float kTurnGapBot = 10.0f;
    static constexpr float kAuthorH = 15.0f;
    static constexpr float kAuthorGap = 3.0f;

    // What the assistant turn's meta row has to say, if anything. The relative
    // time that used to lead this row is gone (Puffin stamps no turn), so the
    // row now carries only STATE — the run subtitle and, while a turn is
    // arriving, "streaming…". Empty means the row is not drawn at all.
    static std::string turn_meta_text(const api::Message& m, bool isLive) {
        std::string s = m.subtitle;
        const std::string live = isLive ? "streaming\xe2\x80\xa6" : std::string();
        if (live.empty()) return s;
        return s.empty() ? live : (s + "  \xc2\xb7  " + live);
    }

    // THE ONE predicate for "does this turn have an author row". bubble_height,
    // the body's start-Y and the draw all ask it, so the measure and the draw
    // cannot disagree about an 18px row (see src/ui/measure_probe.h).
    static bool has_author_row(const api::Message& m, bool isLive,
                               bool showAuthor) {
        return showAuthor && !turn_meta_text(m, isLive).empty();
    }
    static constexpr float kBodyPad = 2.0f;
    static constexpr float kUserPadV = 14.0f;
    static constexpr float kFoldBtnH = 26.0f;

    static float body_text_h(int lines) {
        if (lines < 1) lines = 1;
        return prose_h(lines) + 2.0f * kBodyPad;
    }

    // ---- Line spacing over 100% (the reference's D123401189 / D123401190) --
    //
    // The extra room goes BETWEEN the lines of a message, never above the
    // first. afterhours lays a wrapped label's lines out itself, packed at the
    // face's own height and centred in the box (afterhours_gaps.md #606: no
    // leading on a label), so a block that both wraps and is spaced is drawn
    // as a HOST over one label per wrapped line: each line_pitch() tall,
    // line_gap() between them. The host keeps everything that reads the block
    // as one text -- selection, find bands, links, the text surface -- and
    // tells their layout where the lines went (find_highlight::Leading). The
    // host is the box prose_h() measured, so measure and ink agree.
    static bool spaced_block(int lines) { return lines > 1 && line_gap() > 0.0f; }
    // A reply's paragraph can span several source lines (hard breaks); the
    // room goes between those too, as it does between wrapped lines -- but
    // not above a list item, which the reference spaces as a list
    // (MarkdownBlockView's bulletSpacing), not as lines of one paragraph.
    static float prose_gap_before(bool afterProse, const std::string& line) {
        if (!afterProse || hanabi::md::is_list_item(line)) return 0.0f;
        return line_gap();
    }
    static hanabi::find_highlight::Leading spaced_leading(float top) {
        return hanabi::find_highlight::Leading{line_pitch(), line_gap(), top};
    }
    static ComponentConfig spaced_host_cfg(float h, const char* name) {
        return ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(h)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(name);
    }
    // The lines themselves: the wrap count_lines measured (same wrapper, same
    // width), each line's styled runs cut out of `spans` by byte range.
    static void render_spaced_lines(UIContext<InputAction>& ctx, Entity& host,
                                    const std::string& text,
                                    const std::vector<afterhours::ui::TextSpan>* spans,
                                    float textW, theme::Color ink,
                                    const std::string& face, float top) {
        const std::vector<std::string> lines = wrapped_lines(text, textW);
        std::size_t total = 0;
        if (spans != nullptr)
            for (const auto& sp : *spans) total += sp.text.size();
        const bool cut = spans != nullptr && !spans->empty() && total == text.size();
        const float gap = line_gap();
        std::size_t from = 0;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string& ln = lines[i];
            std::size_t at = ln.empty() ? from : text.find(ln, from);
            if (at == std::string::npos) at = from;
            const std::size_t lo = at;
            const std::size_t hi = at + ln.size();
            from = hi;
            auto cfg = ComponentConfig{}
                .with_label(ln.empty() ? std::string(" ") : ln)
                .with_size(ComponentSize{percent(1.0f), pixels(line_pitch())})
                .with_line_height(pixels(line_pitch()))
                    .with_text_inset(prose_inset_x(), 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::BODY)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("spaced_line");
            const float above = i == 0 ? top : gap;
            if (above > 0.0f) cfg = cfg.with_margin(Margin{.top = pixels(above)});
            if (!face.empty()) cfg = cfg.with_font(face, theme::type::BODY);
            if (cut && !ln.empty()) {
                std::vector<afterhours::ui::TextSpan> part;
                std::size_t off = 0;
                for (const auto& sp : *spans) {
                    const std::size_t a = off;
                    const std::size_t b = off + sp.text.size();
                    off = b;
                    if (b <= lo || a >= hi) continue;
                    const std::size_t s0 = lo > a ? lo - a : 0;
                    const std::size_t s1 = (hi < b ? hi : b) - a;
                    if (s1 <= s0) continue;
                    afterhours::ui::TextSpan piece = sp;
                    piece.text = sp.text.substr(s0, s1 - s0);
                    part.push_back(std::move(piece));
                }
                if (!part.empty()) cfg = cfg.with_styled_label(part);
            }
            div(ctx, mk(host, static_cast<afterhours::EntityID>(i)), cfg);
        }
    }

    // A markdown code-fence line: ``` or ```lang (trimmed of trailing space).
    // Real assistant messages wrap code in fences; without handling them the
    // literal ``` markers render as body text (a clear "not a product" tell).
    // We render the fence markers as ZERO-height (skipped) and the inner lines
    // in a monospace, sunken code style — this keeps every OTHER line's height
    // identical, so the render/measure mirror below stays in lock-step.
    static bool is_code_fence(const std::string& line) {
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        return line.compare(i, 3, "```") == 0;
    }
    // Language token after the opening fence (```ts -> "ts"), upper-cased for
    // the block's lang bar; empty if none.
    static std::string fence_lang(const std::string& line) {
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        i += 3;  // past ```
        std::string lang;
        while (i < line.size() && line[i] != ' ' && line[i] != '`')
            lang += line[i++];
        return fmtutil::to_upper(std::move(lang));  // shared ASCII flip (1c)
    }
    // Fenced-code-block geometry (a single atomic segment in the body scan):
    // a lang-bar header + one row per inner code line, wrapped in a rounded
    // sunken container with a hairline border + vertical margin, matching the
    // mock's `.block`. Heights are shared by render + measure so the
    // virtualization mirror stays exact.
    static constexpr float kCodeBarH = 20.0f;    // lang-bar header height
    // An UNLABELLED fence's header carries only the copy affordance, which is
    // invisible at rest, so it does not need a label's height. Puffin sizes
    // its header to its content the same way and tightens the body's padding
    // with it (`CodeBlockView`: `.padding(top: showsHeader ? 4 : 8)`), which
    // is why the reference's bare fence stands 41px for two lines where
    // hanabi's stood 63.
    static constexpr float kCodeBarBareH = 0.0f;
    // The per-line chip's horizontal padding. Measured off the reference's
    // short line: "exit 65" is 7 mono glyphs and its chip runs x374..435.
    static constexpr float kCodeChipPadX = 6.0f;
    // A code line's own row height, and it is NOT kLinePitch.
    //
    // The reference's two chips are 21px each and stack with no gap between
    // them (`ref/02_thread.png`: x384..1018 y204..224, then x374..435
    // y225..245). Prose in the same bubble is on hanabi's 16px kLinePitch, and
    // sharing one constant put the fence's ink five pixels a line tighter than
    // the frame it is being compared with. The two rhythms are separate in
    // Puffin too -- prose is `scaledFont(size: 13)` laid out by SwiftUI and
    // code is an `NSFont.monospacedSystemFont` inside an AttributedString --
    // so they have no reason to share a number here either.
    static constexpr float kCodeLinePitchPt = 21.0f;
    static float code_line_pitch() { return zoomed(kCodeLinePitchPt); }
    // Air ABOVE the block and INSIDE its top, and none at all below.
    //
    // Measured, not derived: prose ink ends at y176 in the reference, the
    // first chip starts at y204 and the last ends at y245, and the prose under
    // the fence starts inking at y254. That is 28px of air above the chips and
    // 9 below, and the checkout's own arithmetic does not reproduce it --
    // `CodeBlockView` spends 8 above and 8+4 below inside a `VStack(spacing:
    // 6)`, which would put the prose below the fence at y263. The frozen frame
    // is v0.5.5 and the checkout is v0.5.2 (REFERENCE.md), so the PNG wins on
    // pixels: hanabi spends its whole allowance above the block, where the
    // reference spends it.
    static constexpr float kCodeVMarginTop = 15.0f;
    static constexpr float kCodeVMarginBot = 2.0f;
    static constexpr float kCodePadVTop = 6.0f;
    static constexpr float kCodePadVBot = 0.0f;
    // Total height of a code block with `nLines` inner lines.
    // How many code columns fit a block drawn at text width `textW`: the body's
    // 12px left and kLabelInsetX right padding and the chip's own padding come
    // off, and the code font is fixed-width (kt: code wraps between tokens).
    // A markdown image line (ui/md_image.h): the picture when it is a file on
    // this Mac, else a chip. One height function for measure and draw.
    static constexpr float kMdImageMaxH = 320.0f;  // the reference's maxHeight
    static constexpr float kMdImageChipH = 30.0f;
    // The web app's origin: the configured base, else the agentcloud web
    // origin the app-relative addresses an agent writes belong to.
    static std::string md_web_base() {
        const AppComponent* app = app_singleton();
        return (app && !app->webBaseUrl.empty())
                   ? app->webBaseUrl
                   : std::string("https://") + api::agentcloud_hosts::kWebOrigin;
    }
    static hanabi::md_image::Target md_image_target(const hanabi::md_image::Image& im) {
        const std::string base = md_web_base();
        return hanabi::md_image::resolve(im.source, base,
                                         [](const std::string& p) {
                                             std::error_code ec;
                                             return std::filesystem::is_regular_file(p, ec);
                                         });
    }
    static float md_image_h(const hanabi::md_image::Image& im, float textW) {
        const auto t = md_image_target(im);
        if (t.kind == hanabi::md_image::Kind::Local && hanabi::inline_image::available(t.where))
            return 6.0f + hanabi::inline_image::fitted_height(t.where, textW, kMdImageMaxH) + 6.0f;
        return 4.0f + kMdImageChipH + 4.0f;
    }
    static constexpr std::size_t kMinCodeCols = 8;
    static constexpr float kCodeChrome = 12.0f + 6.0f + 2.0f * 6.0f;  // body pads + chip pads
    static float mono_char_w() {
        return std::max(1.0f, theme::text_px_mono("0", theme::type::MD));
    }
    static std::size_t code_cols(float textW) {
        const float avail = textW - kCodeChrome;
        return static_cast<std::size_t>(
            std::max(static_cast<float>(kMinCodeCols), std::floor(avail / mono_char_w())));
    }
    // The text width at which `cols` code columns first fit.
    static float code_cols_need(std::size_t cols) {
        return static_cast<float>(cols) * mono_char_w() + kCodeChrome;
    }
    // WHERE A WRAPPED FENCE'S HEIGHT HOLDS, for the render cache's fit
    // interval (wrap-width units, like count_lines'): a fence whose longest
    // line fits holds at every width down to where that line would wrap; one
    // that wraps holds only while the column count stays the same.
    static hanabi::text::FitInterval code_fit(std::size_t longest, float textW) {
        const float inset2 = 2.0f * afterhours::ui::kTextInset;
        hanabi::text::FitInterval f = hanabi::text::FitInterval::everywhere();
        const std::size_t cols = code_cols(textW);
        if (longest <= cols) {
            if (longest > kMinCodeCols) f.lo = code_cols_need(longest) - inset2;
        } else {
            if (cols > kMinCodeCols) f.lo = code_cols_need(cols) - inset2;
            f.hi = code_cols_need(cols + 1) - inset2;
        }
        return f;
    }
    static std::size_t code_points(const std::string& s) {
        std::size_t n = 0;
        for (const unsigned char c : s) n += (c & 0xC0) != 0x80;
        return n;
    }
    // Where a local picture's drawn height holds: at every width that shows
    // it at its natural width or at the height cap; below that it scales
    // with the width, so only this width.
    static float md_image_settles_at(const std::string& path) {
        float w = 0.0f, h = 0.0f;
        hanabi::inline_image::natural_size(path, w, h);
        if (w <= 0.0f || h <= 0.0f) return 0.0f;
        return std::min(w, kMdImageMaxH * w / h);
    }
    static hanabi::text::FitInterval md_image_fit(const hanabi::md_image::Image& im, float textW) {
        hanabi::text::FitInterval f = hanabi::text::FitInterval::everywhere();
        const auto t = md_image_target(im);
        if (t.kind != hanabi::md_image::Kind::Local || !hanabi::inline_image::available(t.where))
            return f;
        const float inset2 = 2.0f * afterhours::ui::kTextInset;
        const float settle = md_image_settles_at(t.where);
        if (textW >= settle) {
            f.lo = settle - inset2;
        } else {
            f.lo = textW - inset2;
            f.hi = std::nextafter(f.lo, std::numeric_limits<float>::infinity());
        }
        return f;
    }
    static float code_block_h(int nLines, bool labelled = true) {
        if (nLines < 1) nLines = 1;
        return kCodeVMarginTop + (labelled ? kCodeBarH : kCodeBarBareH) +
               (static_cast<float>(nLines) * code_line_pitch() + kCodePadVTop +
                kCodePadVBot) +
               kCodeVMarginBot;
    }

    // ---- Display math (kt-heop, ui/display_math.h) -----------------------
    // One atomic segment, measured and drawn by the same count of typeset
    // (or preserved-source) lines so the virtualisation mirror stays exact.
    static constexpr float kMathPadTop = 6.0f;
    static constexpr float kMathPadBot = 6.0f;
    static float display_math_h(int nLines) {
        if (nLines < 1) nLines = 1;
        return kMathPadTop + prose_h(nLines) + kMathPadBot;
    }
    static std::vector<std::string> display_math_drawn(const std::string& source,
                                                       bool* typeset = nullptr) {
        return hanabi::display_math::rendered_lines(source, prose_glyph_check(), typeset);
    }
    void render_display_math(UIContext<InputAction>& ctx, Entity& parent, int seg,
                             const std::vector<std::string>& lines, bool typeset,
                             const std::string& findQuery, int messageIndex,
                             std::size_t findLine) {
        div(ctx, mk(parent, 51000 + seg),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kMathPadTop)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("display_math_pad"));
        int li = 0;
        for (const std::string& raw : lines) {
            const std::string shown = raw.empty() ? " " : raw;
            auto cfg = ComponentConfig{}
                           .with_label(shown)
                           .with_size(ComponentSize{percent(1.0f), pixels(line_pitch())})
                           .with_transparent_bg()
                           .with_custom_text_color(theme::text_primary())
                           .with_font_size(typeset ? theme::type::BODY : theme::type::MD)
                           .with_text_overflow(TextOverflow::Wrap)
                           .with_alignment(TextAlignment::Center)
                           .with_roundness(0.0f)
                           .with_debug_name("display_math");
            if (!typeset) cfg = cfg.with_font("mono", theme::type::MD);
            const auto ep = mk(parent, 50000 + seg * 64 + li);
            Entity& ent = ep.first.get();
            hanabi::control::mark_text_surface(ent);
            auto& ld = ent.addComponentIfMissing<ecs::LineDrawState>();
            ld.text = raw;
            ld.query = findQuery;
            if (const auto* hits = paint_offsets_for(messageIndex, findLine + static_cast<std::size_t>(li)))
                ld.findOffsets = *hits;
            else
                ld.findOffsets.clear();
            ld.id = ent.id;
            ecs::LineDrawState* ldp = &ld;
            const float fontPx = typeset ? theme::type::BODY : theme::type::MD;
            cfg = cfg.with_on_draw_bg([ldp, fontPx](RectangleType r) {
                hanabi::text_select::draw(ldp->id, r, ldp->text, fontPx);
                if (!ldp->query.empty())
                    hanabi::find_highlight::draw(r, ldp->text, ldp->query, fontPx,
                                                 &ldp->findOffsets);
            });
            auto el = div(ctx, ep, cfg);
            selectable_text(ctx, el.ent(), raw, fontPx);
            ++li;
        }
        div(ctx, mk(parent, 51001 + seg),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kMathPadBot)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("display_math_pad"));
    }

    // ---- Markdown pipe-tables -------------------------------------------
    // A GitHub-style table is a header row of "| a | b |", a separator row of
    // "|---|:--:|---|", then N body rows. We render it as a real grid (header
    // band + zebra-free bordered rows) instead of dumping the raw pipes as
    // text (Gabe: "lets render markdown as table here"). Detection + geometry
    // are shared by render + measure so the virtualization mirror stays exact.
    static constexpr float kTableRowH = 22.0f;    // one table row height
    static constexpr float kTableVMargin = 8.0f;  // margin above + below

    // Split a "| a | b | c |" row into trimmed cells (drops the leading/trailing
    // empty cells the outer pipes create).
    static std::vector<std::string> table_cells(const std::string& line) {
        std::vector<std::string> cells;
        std::string cur;
        // Skip a single leading pipe if present.
        size_t i = 0;
        // A table cell separator is a bare '|' (we don't handle escaped \| —
        // rare in agent output; kept simple + safe).
        for (; i < line.size(); ++i) {
            if (line[i] == '|') {
                cells.push_back(cur);
                cur.clear();
            } else {
                cur += line[i];
            }
        }
        cells.push_back(cur);
        // Trim whitespace on each cell; drop the empty first/last from outer |.
        for (auto& c : cells) {
            size_t a = c.find_first_not_of(" \t");
            size_t b = c.find_last_not_of(" \t");
            c = (a == std::string::npos) ? "" : c.substr(a, b - a + 1);
        }
        if (!cells.empty() && cells.front().empty()) cells.erase(cells.begin());
        if (!cells.empty() && cells.back().empty()) cells.pop_back();
        return cells;
    }
    // A separator row: every cell is only dashes/colons/spaces, and there is at
    // least one dash (so "|---|:--:|" matches but "| a |" does not).
    static bool is_table_separator(const std::string& line) {
        if (line.find('|') == std::string::npos) return false;
        bool sawDash = false;
        for (char c : line) {
            if (c == '-') sawDash = true;
            else if (c != '|' && c != ':' && c != ' ' && c != '\t')
                return false;
        }
        return sawDash;
    }
    // True if the line at `start` begins a table: a pipe row immediately
    // followed by a separator row. Returns the cell count via out-param.
    static bool is_table_start(const std::string& body, size_t start) {
        size_t nl = body.find('\n', start);
        if (nl == std::string::npos) return false;  // need a 2nd line
        std::string l1 = body.substr(start, nl - start);
        if (l1.find('|') == std::string::npos) return false;
        size_t nl2 = body.find('\n', nl + 1);
        std::string l2 = body.substr(nl + 1, (nl2 == std::string::npos)
                                                 ? std::string::npos
                                                 : nl2 - (nl + 1));
        return is_table_separator(l2);
    }
    // Scan a table starting at `start`; fill `rows` (each a cell vector; row 0
    // is the header, the separator row is skipped) and return the byte offset
    // just past the table. Shared by render + measure.
    static size_t scan_table(const std::string& body, size_t start,
                             std::vector<std::vector<std::string>>* rows,
                             std::vector<hanabi::md_table::Align>* aligns = nullptr) {
        size_t p = start;
        int lineIdx = 0;
        while (p <= body.size()) {
            size_t nl = body.find('\n', p);
            size_t end = (nl == std::string::npos) ? body.size() : nl;
            std::string line = body.substr(p, end - p);
            // A table ends at the first line with no pipe (or EOF).
            if (line.find('|') == std::string::npos) break;
            if (lineIdx == 1 && is_table_separator(line)) {
                // The separator row draws nothing; it says how each column
                // aligns (kt-gkph).
                if (aligns) *aligns = hanabi::md_table::alignments(line);
            } else if (rows) {
                rows->push_back(table_cells(line));
            }
            ++lineIdx;
            if (nl == std::string::npos) { p = body.size() + 1; break; }
            p = nl + 1;
        }
        return p;
    }
    // Height of a table with `nRows` rendered rows (header counts as a row).
    // +1px for the hairline divider drawn under the header (when there's a body).
    static float table_h(int nRows) {
        if (nRows < 1) nRows = 1;
        const float divider = (nRows > 1) ? 1.5f : 0.0f;
        return kTableVMargin + static_cast<float>(nRows) * kTableRowH +
               divider + kTableVMargin;
    }
    static std::string table_key(const std::vector<std::vector<std::string>>& rows, int seg) {
        std::string k = "t" + std::to_string(seg) + ":";
        if (!rows.empty() && !rows[0].empty()) k += rows[0][0];
        k += ":" + std::to_string(rows.size());
        return k;
    }
    static int table_rows_drawn(const std::vector<std::vector<std::string>>& rows, bool expanded) {
        const auto cap = hanabi::md_table_ops::cap_rows(static_cast<int>(rows.size()), expanded);
        return cap.shown + (cap.hidden > 0 ? 1 : 0);
    }

    // ---- Markdown headings (H1-H4) --------------------------------------
    // An assistant that structures a long answer writes "## Findings", and the
    // transcript printed the hashes as if they were prose. Detection + geometry
    // live here so the measure pass (rich_body_h) and the draw (render_rich_body)
    // read the SAME numbers: a heading is taller than the body line it replaces,
    // and a height only one of them knows about desyncs every virtualization
    // spacer below it.
    //
    // ATX only ("## Text"), 1-4 hashes, at column 0, with a space after them.
    // Level 5 and 6 stay body text: four sizes already reach body size, and a
    // fifth step would be a heading nobody can see is one. Returns 0 for
    // "not a heading".
    static int md_heading_level(const std::string& line) {
        size_t i = 0;
        while (i < line.size() && line[i] == '#') ++i;
        if (i == 0 || i > 4) return 0;
        if (i >= line.size() || line[i] != ' ') return 0;
        if (line.find_first_not_of(' ', i) == std::string::npos) return 0;
        return static_cast<int>(i);
    }
    // The heading's own text: hashes, the space after them, and a closing run
    // of hashes ("## Text ##") removed. Inline markers are resolved the same
    // way a body line's are, so "## **Done**" is not drawn with its asterisks.
    static std::string md_heading_text(const std::string& line) {
        size_t b = line.find_first_not_of('#');
        if (b == std::string::npos) return "";
        b = line.find_first_not_of(' ', b);
        if (b == std::string::npos) return "";
        size_t e = line.find_last_not_of(" \t");
        while (e > b && line[e] == '#') --e;
        while (e > b && (line[e] == ' ' || line[e] == '\t')) --e;
        return md_visible(line.substr(b, e - b + 1));
    }
    // The heading type scale, from the tokens: 20/17/15/13, with 4/3/2/0
    // above each level. Hanabi had its own four numbers here, chosen against
    // each other, and H4 sat at 13.5 so it would stay above the body — the
    // reference puts it at the body size and lets the weight say it's a
    // heading.
    //
    // The font goes through theme::type, so it carries the face's point scale
    // as well as the zoom and the side scale the scope already applied. The
    // old constants multiplied by the zoom alone, which drew every heading
    // about a fifth smaller than its point size.
    static float heading_font(int level) {
        return theme::type::transcript_heading(level);
    }
    // Row height is the measured line for the size, not a multiplier on the
    // fontstash pixel height. Measure and render still agree on the first
    // frame, because neither one asks the font context.
    static float heading_line_h(int level) {
        const int held = level < 1 ? 1 : (level > 4 ? 4 : level);
        const float pt =
            theme::type_scale::transcript::kHeading[static_cast<std::size_t>(held - 1)];
        const float line = theme::type_scale::measured_line_height(
                               theme::type_scale::MeasuredFace::Chrome, pt)
                               .value_or(pt * 1.3f);
        return std::round(line * static_cast<float>(text_zoom() * side_pitch_factor()));
    }
    static float heading_gap_top(int level) {
        const int held = level < 1 ? 1 : (level > 4 ? 4 : level);
        return theme::type_scale::transcript::kHeadingSpaceAbove[
            static_cast<std::size_t>(held - 1)];
    }
    // Total height of a heading segment: the leading gap plus the text row.
    // The ONE place either path gets this number.
    static float heading_seg_h(int level, int lines) {
        if (lines < 1) lines = 1;
        return heading_gap_top(level) +
               static_cast<float>(lines) * heading_line_h(level);
    }
    // Measured height of the heading on `line` when wrapped to `textW`.
    static float heading_seg_h_for(const std::string& line, float textW) {
        const int level = md_heading_level(line);
        const std::string text = md_heading_text(line);
        return heading_seg_h(level,
                             count_lines(text, textW, heading_font(level)));
    }

    // Total pixel height of `render_rich_body(body, textW)` — MUST mirror that
    // method's per-segment layout exactly (blank line = half pitch, else
    // segLines*pitch) so virtualization spacers line up with what renders.
    // The measure the line counter probes with (count_lines' lambda), so a
    // "does the whole line fit" answer here is the counter's own first probe.
    static float line_advance(const std::string& line, float fontPx) {
        return afterhours::ui::measure_text_line(
                   line, afterhours::ui::UIComponent::DEFAULT_FONT, fontPx)
            .x;
    }

    // The widest hard line of a FLAT body, at the body font: the wrap width
    // at or above which count_lines(body, w) is the hard line count.
    static float natural_advance_flat(const std::string& body) {
        hanabi::prof::Scope _p("text.natural_advance");
        float widest = 0.0f;
        std::size_t start = 0;
        static std::string line;
        while (start <= body.size()) {
            const std::size_t nl = body.find('\n', start);
            const std::size_t end = (nl == std::string::npos) ? body.size() : nl;
            line.assign(body, start, end - start);
            if (!line.empty())
                widest = std::max(widest, line_advance(line, theme::type::BODY));
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return widest;
    }

    // The same for a RICH body: one segment walk, mirroring rich_body_h's --
    // a heading line is measured at its heading font, a paragraph line as
    // md_visible() at the body font, and tables and code blocks contribute
    // nothing because their heights do not depend on the width. Any line
    // this over-measures (a trailing space, say) only makes the rule fire
    // later; it cannot make it fire wrongly, because the counter's own probe
    // on that line measures a prefix of what is measured here.
    //
    // This covers the HEIGHT only. A rich entry's line_count is count_lines
    // over the RAW body -- markers, fences and table rows included, every
    // line at the body font -- and "**bold text**" is wider than "bold text",
    // so a raw line can still wrap where its visible text fits; served at a
    // wider width, that count is stale by the lines the markers cost, and
    // the fold at kFoldLines can go the wrong way. measured() takes the max
    // of this and natural_advance_flat(body) -- the raw pass is exactly the
    // counter's first probe per hard line -- so `unwrapped` means both the
    // height and the count are the hard-line answer at every wider width.
    static float natural_advance_rich(const std::string& body) {
        hanabi::prof::Scope _p("text.natural_advance");
        float widest = 0.0f;
        std::size_t start = 0;
        while (start <= body.size()) {
            const std::size_t nl = body.find('\n', start);
            const std::size_t end = (nl == std::string::npos) ? body.size() : nl;
            const std::string line = body.substr(start, end - start);
            if (is_table_start(body, start)) {
                std::vector<std::vector<std::string>> rows;
                start = scan_table(body, start, &rows);
                continue;
            }
            if (!is_code_fence(line)) {
                if (const auto math = hanabi::display_math::block_at(body, start)) {
                    for (const std::string& drawn : display_math_drawn(math->source))
                        widest = std::max(widest, line_advance(drawn, theme::type::BODY));
                    start = math->after;
                    continue;
                }
            }
            if (is_code_fence(line)) {
                std::size_t p = (nl == std::string::npos) ? body.size() : nl + 1;
                while (p <= body.size()) {
                    const std::size_t n2 = body.find('\n', p);
                    const std::size_t e2 = (n2 == std::string::npos) ? body.size() : n2;
                    std::string cl = body.substr(p, e2 - p);
                    if (is_code_fence(cl)) {
                        p = (n2 == std::string::npos) ? body.size() : n2 + 1;
                        break;
                    }
                    // A fence wraps now (code_wrap.h): its widest line is
                    // what it needs to stay unwrapped at a wider width.
                    for (size_t t = cl.find('\t'); t != std::string::npos; t = cl.find('\t', t))
                        cl.replace(t, 1, "  ");
                    const std::size_t n = code_points(cl);
                    if (n > kMinCodeCols)
                        widest = std::max(widest, code_cols_need(n) - 2.0f * afterhours::ui::kTextInset);
                    if (n2 == std::string::npos) { p = body.size() + 1; break; }
                    p = n2 + 1;
                }
                start = p;
                continue;
            }
            if (const auto im = hanabi::md_image::parse_line(line)) {
                const auto t = md_image_target(*im);
                if (t.kind == hanabi::md_image::Kind::Local && hanabi::inline_image::available(t.where))
                    widest = std::max(widest, md_image_settles_at(t.where) -
                                                  2.0f * afterhours::ui::kTextInset);
                if (nl == std::string::npos) break;
                start = nl + 1;
                continue;
            }
            if (const int level = md_heading_level(line); level > 0) {
                widest = std::max(widest, line_advance(md_heading_text(line),
                                                       heading_font(level)));
            } else {
                const std::string vis = md_visible(line);
                if (!vis.empty())
                    widest = std::max(widest, line_advance(vis, theme::type::BODY));
            }
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return widest;
    }

    static float rich_body_h(const std::string& bodyIn, float textW) {
        hanabi::prof::Scope _p("text.rich_body_h");
        // A paragraph under a list gets a paragraph's gap (ui/md_list_gap.h);
        // render_rich_body applies the same rule, so measure and draw agree.
        std::string gapped;
        const std::string& body = hanabi::md::list_gapped(bodyIn, gapped);
        float h = 0.0f;
        size_t start = 0;
        bool prevProse = false;
        int tableSeg = 0;
        while (start <= body.size()) {
            size_t nl = body.find('\n', start);
            size_t end = (nl == std::string::npos) ? body.size() : nl;
            std::string line = body.substr(start, end - start);
            // Line spacing's room between two lines of one paragraph
            // (prose_gap_before); every block but a prose line resets it.
            const bool afterProse = prevProse;
            prevProse = false;
            // ---- Markdown table: ONE atomic segment (mirror render) --------
            if (is_table_start(body, start)) {
                std::vector<std::vector<std::string>> rows;
                size_t p = scan_table(body, start, &rows);
                const bool expanded = app_singleton() != nullptr &&
                                      app_singleton()->expandedTables.count(table_key(rows, tableSeg)) != 0;
                h += table_h(table_rows_drawn(rows, expanded));
                ++tableSeg;
                start = p;
                continue;
            }
            // ---- Display math: ONE atomic segment (mirror render) ---------
            if (!is_code_fence(line)) {
                if (const auto math = hanabi::display_math::block_at(body, start)) {
                    h += display_math_h(static_cast<int>(display_math_drawn(math->source).size()));
                    start = math->after;
                    continue;
                }
            }
            if (is_code_fence(line)) {
                // A closed ```chart fence that parses is a chart; one that
                // does not keeps its source under a line saying why. Mirrors
                // render_rich_body.
                float chartReasonH = 0.0f;
                if (hanabi::chart::is_chart_lang(fence_lang(line))) {
                    std::string src;
                    std::size_t after = 0;
                    const std::size_t from = (nl == std::string::npos) ? body.size() : nl + 1;
                    if (chart_fence_body(body, from, src, after)) {
                        const auto ce = chart_entry(src);
                        if (ce->parse.ok()) {
                            h += chart_block_h(*ce->parse.spec);
                            start = after;
                            continue;
                        }
                        chartReasonH = chart_reason_h(ce->parse.failure, textW);
                    }
                }
                h += chartReasonH;
                // A fenced block is ONE atomic segment: scan to its closing
                // fence, count inner lines, add the whole block's height. Both
                // render + measure do this identical scan so heights agree.
                int codeLines = 0;
                std::size_t codeLongest = 0;
                size_t p = (nl == std::string::npos) ? body.size() : nl + 1;
                while (p <= body.size()) {
                    size_t n2 = body.find('\n', p);
                    size_t e2 = (n2 == std::string::npos) ? body.size() : n2;
                    std::string cl = body.substr(p, e2 - p);
                    if (is_code_fence(cl)) {  // closing fence
                        p = (n2 == std::string::npos) ? body.size() : n2 + 1;
                        break;
                    }
                    // A long line wraps between tokens -- as many rows as
                    // the draw makes (tabs are two columns there too).
                    for (size_t t = cl.find('\t'); t != std::string::npos; t = cl.find('\t', t))
                        cl.replace(t, 1, "  ");
                    codeLines += static_cast<int>(hanabi::code_wrap::count(cl, code_cols(textW)));
                    codeLongest = std::max(codeLongest, code_points(cl));
                    if (n2 == std::string::npos) { p = body.size() + 1; break; }
                    p = n2 + 1;
                }
                if (hanabi::text::FitInterval* sink = fit_interval_sink())
                    sink->merge(code_fit(codeLongest, textW));
                const bool cardMeasured =
                    diff_card_applies(fence_lang(line), body,
                                      (nl == std::string::npos) ? body.size() : nl + 1);
                h += code_block_h(codeLines, cardMeasured || !fence_lang(line).empty());
                start = p;
                continue;
            }
            // ---- Markdown image: one segment (the picture or its chip) ------
            if (const auto im = hanabi::md_image::parse_line(line)) {
                h += md_image_h(*im, textW);
                if (hanabi::text::FitInterval* sink = fit_interval_sink())
                    sink->merge(md_image_fit(*im, textW));
                if (nl == std::string::npos) break;
                start = nl + 1;
                continue;
            }
            // ---- Heading: one segment, taller than a body line -------------
            if (md_heading_level(line) > 0) {
                h += heading_seg_h_for(line, textW);
                if (nl == std::string::npos) break;
                start = nl + 1;
                continue;
            }
            // VISIBLE length (markers removed) so inline **bold**/`code`/_em_
            // don't inflate the wrapped line count — must match render, which
            // wraps the same visible text (md_to_spans).
            const std::string vis = md_visible(line);
            if (vis.empty()) {
                h += kBlankPitch;
            } else {
                // Measured, not divided: must mirror render_rich_body below.
                h += prose_gap_before(afterProse, line) + prose_h(count_lines(vis, textW));
                prevProse = true;
            }
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return h;
    }

    // Renderer-accurate height for a SINGLE wrapped box (user bubble / tool).
    //
    // This used to say afterhours "wraps on spaces only and treats \n as a
    // char", and counted length/perLine accordingly. That stopped being true:
    // the wrapper honours hard newlines now, so a three-line message measured
    // as one line and the bubble clipped. Measuring with the wrapper itself
    // cannot drift from it again.
    static float flat_body_h(const std::string& body, float textW) {
        return prose_h(count_lines(body, textW)) + 2.0f * kBodyPad;
    }

    // Memoized display body + measured height for a message, keyed by
    // (id, wrap width). Recomputed only on a miss / width change — a static
    // transcript is measured ONCE, not every frame (the core perf fix).
    // `rich` selects the assistant per-line layout vs the flat single-box one.
    const ecs::model::MsgRender& measured(const api::Message& m, float textW,
                                          bool isLive, int index,
                                          AppComponent::StreamPhase phase,
                                          bool rich) {
        // A message's thread references are drawn by title, so a rename
        // changes what is measured: the drawn names ride in the key.
        const hanabi::mention::Titled refs = titled_refs_of(m);
        const auto drawn_source = [&]() {
            return refs.labels.empty() && refs.text.empty() ? display_source(m) : refs.text;
        };
        const std::string key =
            (m.id.empty() ? ("i" + std::to_string(index)) : m.id) +
            (rich ? "|r" : "|f") + zoom_key() +
            (refs.signature.empty() ? std::string() : "|t" + refs.signature);
        const std::size_t staleWas =
            hanabi::prof::enabled() ? render_cache().stale() : 0;
        if (!isLive) {
            const std::size_t naturalWas = render_cache().natural();
            if (const auto* hit = render_cache().get(key, textW,
                                                     text_wrap_width(textW),
                                                     m.text)) {
                hanabi::prof::tick("cache.msgrender_hit");
                // HANABI_NATURAL_AUDIT=1: every hit the natural-width rule
                // served is re-measured the long way and compared. The rule
                // is exact by the wrapper's own logic; this is the check that
                // says so on the real fixtures, and scripts/resize_drive_gate.sh
                // runs with it on.
                static const bool audit = [] {
                    const char* v = std::getenv("HANABI_NATURAL_AUDIT");
                    return v && *v && std::string_view(v) != "0";
                }();
                if (render_cache().natural() != naturalWas) {
                    // Served at a width the pair does not hold: by the
                    // natural rule when nothing wrapped, by the interval
                    // when something did. The second is the new count and
                    // the one the big scene's gate should see rise above 0.
                    hanabi::prof::tick(std::isfinite(hit->fit_hi)
                                           ? "cache.interval_hit"
                                           : "cache.natural_hit");
                }
                if (audit && render_cache().natural() != naturalWas) {
                    std::string body = strip_inline_md(drawn_source());
                    if (!rich) body = strip_inline_markers(body);
                    const int lines = count_lines(body, textW);
                    const float h = rich ? rich_body_h(body, textW)
                                         : flat_body_h(body, textW);
                    hanabi::prof::tick("cache.natural_audited");
                    if (lines != hit->line_count || h != hit->height) {
                        hanabi::prof::tick("cache.natural_mismatch");
                        std::fprintf(stderr,
                                     "[natural-audit] MISMATCH %s w=%.2f "
                                     "cached lines=%d h=%.2f direct lines=%d "
                                     "h=%.2f natural=%.2f\n",
                                     key.c_str(), textW, hit->line_count,
                                     hit->height, lines, h,
                                     hit->natural_advance);
                    }
                }
                return *hit;
            }
            hanabi::prof::tick("cache.msgrender_miss");
            hanabi::prof::tick(render_cache().stale() > staleWas
                                   ? "cache.miss_widthstale"
                                   : "cache.miss_absent");
        }
        ecs::model::MsgRender r;
        // Rich (assistant) path KEEPS inline markers so render_rich_body can
        // color them as spans (gap upstream a1b9a4b); the flat (user) path strips them since
        // it renders one plain label. Both go through normalize_md_lines
        // (bullets / rules) via strip_inline_md.
        r.body = strip_inline_md(drawn_source());
        if (!rich) r.body = strip_inline_markers(r.body);
        if (isLive) {
            if (r.body.empty() ||
                phase == AppComponent::StreamPhase::Thinking)
                r.body = "thinking\xe2\x80\xa6";
            else
                r.body += " |";
        }
        // Every width-dependent term of the count and the height below goes
        // through count_lines (tables, code blocks and blank lines are flat
        // in the width; see rich_body_h), so the widths this entry holds at
        // are the intersection of what every count it asked for holds at --
        // collected here off the counter's own probes. That is what lets a
        // message that WRAPS be served at the next width of a resize drag
        // without re-measuring, exactly, for as long as none of its line
        // breaks would move; MsgRender::fit_lo/fit_hi.
        hanabi::text::FitInterval holds = hanabi::text::FitInterval::everywhere();
        {
            ScopedFitSink sink(&holds);
            r.line_count = count_lines(r.body, textW);  // logical lines (for fold)
            r.wrap_w = textW;
            r.height = rich ? rich_body_h(r.body, textW)
                            : flat_body_h(r.body, textW);
        }
        r.fit_lo = holds.lo;
        r.fit_hi = holds.hi;
        // Whether this entry is good at every wider width too; see MsgRender.
        // Not for the live row, whose body changes every frame anyway.
        if (!isLive) {
            const float known = render_cache().known_natural_advance(key, m.text);
            r.natural_advance =
                known >= 0.0f ? known
                : rich ? std::max(natural_advance_rich(r.body),
                                  natural_advance_flat(r.body))
                       : natural_advance_flat(r.body);
            r.unwrapped = text_wrap_width(textW) >= r.natural_advance;
        }
        if (isLive) {
            static ecs::model::MsgRender liveSlot;
            liveSlot = std::move(r);
            return liveSlot;
        }
        const ecs::model::MsgRender& out = render_cache().put(key, m.text, std::move(r));
        hanabi::prof::gauge("cache.msgrender_entries",
                            render_cache().total_size());
        hanabi::prof::gauge("cache.msgrender_threads", render_cache().threads());
        return out;
    }

    static void invalidate_item_geometry(int messageIndex = -1) {
        const Pane* pane = painting_pane();
        if (pane == nullptr || !pane->openSession) return;
        const std::string& id = pane->openSession->summary.id;
        for (int paneIndex = 0; paneIndex < 2; ++paneIndex) {
            const std::string key = model::pane_key(paneIndex, id);
            if (messageIndex < 0)
                model::transcript_ledgers().mark_all_dirty();
            else
                model::transcript_ledgers().mark_dirty(
                    key, static_cast<std::size_t>(messageIndex));
        }
    }

    bool is_folded(const api::Message& m, int index, int lineCount,
                   bool isLive) {
        if (isLive || lineCount <= kFoldLines) return false;
        // Folding is a preference: a reader who would rather scroll than
        // click can turn it off, and then nothing is ever hidden behind a
        // button. Answered before the fold state so an off setting cannot
        // leave a stale "Show more" measured into the height.
        if (!fold_long_messages()) return false;
        AppComponent* app = app_singleton();
        // A folded message shows its first few lines, so a match below the
        // fold is counted and cannot be painted. Rather than exclude those
        // matches — they are real, and hiding them would make find useless on
        // exactly the long messages it is for — a live query unfolds any
        // message that contains one.
        // An operator that excludes this row excludes it here too: unfolding
        // a message find will not highlight would open it for nothing.
        Pane* pane = painting_pane();
        if (pane && pane->findOpen &&
            pane->findMemo.message_has_match(static_cast<std::size_t>(index)))
            return false;
        const std::string mkey =
            m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
        return !(app && app->expandedMsgs.count(mkey) != 0);
    }

    // TEMPORARY (HANABI_PROBE_MEASURE=1): read back the height the LAYOUT
    // ENGINE resolved for each turn drawn last frame and hold it against what
    // bubble_height promised the virtualizer. afterhours offers no "how tall
    // did that element come out" call, so this walks the UI collection for the
    // turn elements by debug name.
    static void probe_drawn_turns() {
        if (!hanabi::mprobe::on()) return;
        auto q = afterhours::EntityQuery<>(
                     afterhours::ui::UICollectionHolder::get().collection,
                     {.ignore_temp_warning = true})
                     .whereHasComponent<afterhours::ui::UIComponent>()
                     .whereHasComponent<afterhours::ui::UIComponentDebug>()
                     .gen();
        for (afterhours::Entity& e : q) {
            const std::string& n =
                e.get<afterhours::ui::UIComponentDebug>().name();
            const bool user = n.rfind("user_turn#", 0) == 0;
            const bool asst = n.rfind("asst_turn#", 0) == 0;
            if (!user && !asst) continue;
            if (!e.get<afterhours::ui::UIComponent>().was_rendered_to_screen)
                continue;
            const std::string idx = n.substr(n.find('#') + 1);
            // The resolved rect is the turn's CONTENT box; its own margins are
            // outside it and are the same two constants the measure adds.
            const float margins =
                (user ? (kTurnGapTop + 10.0f) : (kTurnGapTop + 8.0f)) +
                kTurnGapBot;
            hanabi::mprobe::observe(
                "turn#" + idx,
                e.get<afterhours::ui::UIComponent>().rect().height + margins);
        }
    }

    // ---- Item height functions (mirror the render layout exactly) ----------
    float bubble_height(const api::Message& m, float paneWidth, bool isLive,
                        int index, bool showAuthor = true) {
        hanabi::prof::Scope _p("measure.bubble_h");
        if (m.role == api::Role::System) return 22.0f + 16.0f;
        if (!isLive && draws_no_bubble(m)) return 0.0f;
        const bool isUser = (m.role == api::Role::User);
        if (isUser) {
            const UserBox box = user_box(m, paneWidth, isLive, index,
                                         AppComponent::StreamPhase::Idle);
            const auto& mr = measured(m, box.textW, isLive, index,
                                      AppComponent::StreamPhase::Idle,
                                      /*rich=*/false);
            // +12px for the sync-glyph child under the body when sync!=None
            // (a real ✓/✓✓ corner mark, gap #28 now fixed); server-loaded
            // messages (sync==None) add nothing. Mirrors render_bubble.
            const float syncH = (m.sync != api::SyncState::None) ? 12.0f : 0.0f;
            // Link-preview cards under the reader's own message too (kt-nede):
            // the strip is a child of the bubble, so its height is inside the
            // bubble's own pads. Mirrors render_bubble's user path.
            AppComponent* app = app_singleton();
            const std::string mkey =
                m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
            const float stripH =
                (!isLive && app) ? link_strip_h(*app, m, mkey) : 0.0f;
            // kBubblePadTop/Bot are the bubble's OWN padding, the same two
            // numbers render_bubble hands to with_padding. The old code used a
            // single kUserPadV=14 here while the draw padded 8+9=17, so every
            // user message measured 3px shorter than it drew.
            return kTurnGapTop + 10.0f + kBubblePadTop + mr.height + syncH +
                   stripH + kBubblePadBot + kTurnGapBot;
        }
        float textW = asst_text_w(paneWidth);
        const auto& mr = measured(m, textW, isLive, index,
                                  AppComponent::StreamPhase::Idle,
                                  /*rich=*/true);
        bool folded = is_folded(m, index, mr.line_count, isLive);
        float bodyH = folded
                          ? rich_body_h(first_n_lines(mr.body, textW, kFoldLines),
                                        textW)
                          : mr.height;
        // + the assistant bubble's own vertical padding, which the draw
        // applies as with_padding on the bubble the body now lives in.
        float h = kTurnGapTop + 8.0f +
                  ((has_author_row(m, isLive, showAuthor) ||
                    (showAuthor && turn_starred_at(index)))
                       ? (kAuthorH + kAuthorGap)
                       : 0.0f) +
                  kBubblePadTop + bodyH + kBubblePadBot +
                  kTurnGapBot;
        AppComponent* app = app_singleton();
        const std::string mkey =
            m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
        bool expanded = app && app->expandedMsgs.count(mkey) != 0;
        if (!isLive && (folded || (expanded && mr.line_count > kFoldLines)))
            h += kFoldBtnH;
        // Inline image term (mirrors render_bubble's asst_image element:
        // margin.top 8 + fitted image height + margin.bottom 4).
        if (!m.image_path.empty() &&
            hanabi::inline_image::available(m.image_path))
            h += 8.0f + hanabi::inline_image::fitted_height(m.image_path, textW) +
                 4.0f;
        if (!m.attachments.empty())
            h += 6.0f + 22.0f * static_cast<float>(m.attachments.size());
        if (!isLive && app) h += link_strip_h(*app, m, mkey);
        return h;
    }

    // ---- Link-preview cards (api/link_preview.h; puffin_gaps.md D53) -------
    // A diff, task or knot named in a message draws as a card under it: an id row
    // (id, then a task's or knot's priority badge, then the status badge), the
    // title, and a footer (board, type, owner, "Created 3d ago"). The card is
    // PowerTools' layout, capped at its 320px. A message with three or more
    // shows a count and the first two, with "Show all N" -- the reference
    // scrolls such a run sideways, which afterhours has no gesture for; the
    // point either way is that a pasted list of fifty diffs cannot push the
    // rest of the conversation a hundred screens away. A card is a link: a
    // click opens its page. Nothing draws while a reply streams, and a
    // reference with no card (not fetched yet, or not one this viewer may
    // see) draws nothing at all -- the plain id stays.
    static constexpr float kCardMaxW = 320.0f;
    static constexpr float kCardPadV = 8.0f;
    static constexpr float kCardIdRowH = 16.0f;
    static constexpr float kCardTitleH = 17.0f;
    static constexpr float kCardFooterH = 14.0f;
    static constexpr float kCardGap = 4.0f;
    static constexpr float kStripTop = 8.0f;
    static constexpr float kStripCountH = 16.0f;
    static constexpr float kStripMoreH = 22.0f;
    static constexpr std::size_t kStripCollapsed = 2;
    std::uint64_t linkRevisionSeen_ = 0;

    static float link_card_h(const api::link_preview::Card& c) {
        const bool footer = !api::link_preview::footer(c, capture_clock::display_now()).empty();
        return kCardPadV + kCardIdRowH + kCardGap + kCardTitleH +
               (footer ? 3.0f + kCardFooterH : 0.0f) + kCardPadV;
    }
    static float link_strip_h(const AppComponent& app, const api::Message& m,
                              const std::string& mkey) {
        if (!api::link_preview::shows_cards(m.role)) return 0.0f;
        const auto cards = app.link_cards(m.text);
        if (cards.empty()) return 0.0f;
        const bool run = cards.size() > kStripCollapsed;
        const bool all = !run || app.linkPreviews.expanded.count(mkey) != 0;
        const std::size_t shown = all ? cards.size() : kStripCollapsed;
        float h = kStripTop + (run ? kStripCountH + kCardGap : 0.0f);
        for (std::size_t i = 0; i < shown; ++i) h += link_card_h(cards[i]) + kCardGap;
        if (run) h += kStripMoreH;
        return h;
    }

    static theme::Color tone_color(api::link_preview::Tone t) {
        switch (t) {
            case api::link_preview::Tone::Settled: return theme::status_review();
            case api::link_preview::Tone::Active: return theme::accent();
            case api::link_preview::Tone::Wrong: return theme::status_blocked();
            case api::link_preview::Tone::Quiet: break;
        }
        return theme::text_faint();
    }

    void render_link_strip(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                           const api::Message& m, const std::string& mkey, float textW) {
        namespace lp = api::link_preview;
        if (!lp::shows_cards(m.role)) return;
        const auto cards = app.link_cards(m.text);
        if (cards.empty()) return;
        const bool run = cards.size() > kStripCollapsed;
        const bool all = !run || app.linkPreviews.expanded.count(mkey) != 0;
        const std::size_t shown = all ? cards.size() : kStripCollapsed;
        const float cardW = std::min(kCardMaxW, textW);
        auto strip = div(ctx, mk(parent, 8),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(textW), children()})
                .with_margin(Margin{.top = pixels(kStripTop)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("link_strip"));
        if (run)
            div(ctx, mk(strip.ent(), 1),
                ComponentConfig{}
                    .with_label(lp::count_label(cards))
                    .with_size(ComponentSize{pixels(cardW), pixels(kStripCountH)})
                    .with_margin(Margin{.bottom = pixels(kCardGap)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::XS)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("link_strip_count"));
        const auto cardBg = theme::over(theme::panel_bg_2(), theme::panel_bg());
        const auto now = capture_clock::display_now();
        for (std::size_t i = 0; i < shown; ++i) {
            const lp::Card& c = cards[i];
            const std::string footer = lp::footer(c, now);
            const float h = link_card_h(c);
            // button(), not a held-press listener: a press that expanded the
            // strip must not land on the card that appears under it.
            auto card = button(ctx, mk(strip.ent(), 10 + static_cast<int>(i)),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(cardW), pixels(h)})
                    .with_margin(Margin{.bottom = pixels(kCardGap)})
                    .with_padding(Padding{.top = pixels(kCardPadV), .right = pixels(10),
                                          .bottom = pixels(kCardPadV), .left = pixels(10)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_custom_background(cardBg)
                    .with_custom_hover_bg(theme::hover_over(cardBg))
                    .with_border(theme::border(), pixels(1.0f))
                    .with_corner_radius(8.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name("link_card_" + c.id));
            if (card) hanabi::links::open(c.url);
            auto idRow = div(ctx, mk(card.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(kCardIdRowH)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("link_card_idrow"));
            div(ctx, mk(idRow.ent(), 1),
                ComponentConfig{}
                    .with_label(c.id)
                    .with_size(ComponentSize{children(), pixels(kCardIdRowH)})
                    .with_margin(Margin{.right = pixels(6)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font("mono", theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("link_card_id"));
            const auto badge = [&](int id, const std::string& label, lp::Tone tone, const char* dbg) {
                if (label.empty()) return;
                const theme::Color fg = tone_color(tone);
                div(ctx, mk(idRow.ent(), id),
                    ComponentConfig{}
                        .with_label(label)
                        .with_size(ComponentSize{children(), pixels(14)})
                        .with_margin(Margin{.right = pixels(4)})
                        .with_padding(Padding{.right = pixels(5), .left = pixels(5)})
                        .with_custom_background(
                            theme::over(theme::Color{fg.r, fg.g, fg.b, 38}, cardBg))
                        .with_custom_text_color(fg)
                        .with_font_size(theme::type::MICRO)
                        .with_alignment(TextAlignment::Center)
                        .with_roundness(1.0f)
                        .with_debug_name(dbg));
            };
            badge(2, lp::priority_label(c), lp::priority_tone(c), "link_card_priority");
            badge(3, lp::status_label(c), lp::status_tone(c), "link_card_status");
            div(ctx, mk(card.ent(), 2),
                ComponentConfig{}
                    .with_label(c.title)
                    .with_size(ComponentSize{percent(1.0f), pixels(kCardTitleH)})
                    .with_margin(Margin{.top = pixels(kCardGap)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("link_card_title"));
            if (!footer.empty())
                div(ctx, mk(card.ent(), 3),
                    ComponentConfig{}
                        .with_label(footer)
                        .with_size(ComponentSize{percent(1.0f), pixels(kCardFooterH)})
                        .with_margin(Margin{.top = pixels(3)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::XS)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f)
                        .with_debug_name("link_card_footer"));
        }
        if (run) {
            const std::string label = all ? "Show fewer"
                                          : "Show all " + std::to_string(cards.size());
            if (button(ctx, mk(strip.ent(), 2),
                       ComponentConfig{}
                           .with_label(label)
                           .with_size(ComponentSize{children(), pixels(kStripMoreH)})
                           .with_padding(Padding{.right = pixels(11), .left = pixels(11)})
                           .with_custom_background(theme::panel_bg_2())
                           .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                           .with_custom_text_color(theme::text_secondary())
                           .with_font_size(theme::type::SM)
                           .with_alignment(TextAlignment::Center)
                           .with_cursor(afterhours::ui::CursorType::Pointer)
                           .with_roundness(0.35f)
                           .with_debug_name("link_strip_more"))) {
                if (all) app.linkPreviews.expanded.erase(mkey);
                else app.linkPreviews.expanded.insert(mkey);
                invalidate_item_geometry(-1);
            }
        }
    }

    // Max bubble content width — caps the reading column so a conversational
    // message doesn't run edge-to-edge across the wide pane (v3 #8). Puffin
    // does not spell this cap as a number: its user row is
    // `HStack(spacing: 6) { Spacer(minLength: 60); avatar; bubble }` inside the
    // 736px content column, so the cap is whatever is left once the spacer,
    // the two 6pt gaps and the 20pt avatar have taken their share — 644. It
    // was 620 here, guessed as "~70 characters at this font"; the arithmetic
    // is the same shape and lands 24px wider.
    static constexpr float kBubbleCap = 644.0f;

    // ---- Bubble geometry --------------------------------------------------
    // A user message is a right-aligned indigo bubble that HUGS its text, with
    // a circular avatar to its left; an assistant message is a left-aligned
    // dark bubble of fixed width. Every number here is used by BOTH the
    // measure pass and the draw — see user_box() / asst_text_w(), which exist
    // so there is only one copy.
    //
    // These were read off the 1x reference PNG. They are now read off Puffin's
    // own source instead (`Sources/Views/AgentcloudTranscriptView.swift`,
    // `BubbleRowView` / `BubbleAvatar`), because a downsample cannot tell a
    // 20pt circle from a 22pt one and cannot tell a corner radius at all. Each
    // constant below names the Swift it came from; where the PNG and the
    // source disagree the source wins, EXCEPT for kBubblePadX — see below.
    //
    // afterhours insets a label's text horizontally inside its own rect (the
    // wrap width is the rect less ~10px, and the first glyph lands ~6px in), so
    // a 13px visual gap between the bubble edge and the first glyph is a 7px
    // padding plus that inset. kLabelInsetX is that fudge, named so the next
    // reader knows it is the library's, not a design choice.
    static constexpr float kLabelInsetX = 6.0f;
    // Puffin's `.padding(.horizontal, 12)` and this 13 are not in conflict:
    // 12 is text-origin to bubble edge, 13 is first INK to bubble edge, and
    // the leading side bearing of a lowercase glyph at 13px is the 1px between
    // them. Measured on the reference: bubble left 752, first lit pixel 765.
    static constexpr float kBubblePadX = 13.0f;   // bubble edge -> first glyph
    static constexpr float kBubbleCfgPadX = kBubblePadX - kLabelInsetX;
    static constexpr float kBubblePadTop = 8.0f;
    static constexpr float kBubblePadBot = 7.0f;
    // `RoundedRectangle(cornerRadius: 10)`. Confirmed on the reference: the
    // top row of the bubble is inset 6.9px from its left edge, which is the
    // chord of a radius-10 arc at half a pixel down and nothing else.
    static constexpr float kBubbleCorner = 10.0f;  // px, not a fraction
    // These three were taken from the Swift and then confirmed, to the pixel,
    // against a reference the source was not consulted for: in
    // ref/02_thread.png the avatar disc is x 791..811 (20 across), its left
    // edge is 6 clear of the bubble at x 817, and its top is 6 below the
    // bubble's at y 95. When the source and an independent measurement agree
    // exactly, the constant is settled and the next reader need not re-derive
    // it.
    static constexpr float kAvatarD = 20.0f;      // BubbleAvatar.diameter
    static constexpr float kAvatarGap = 6.0f;     // the user row's HStack spacing
    static constexpr float kAvatarTop = 6.0f;     // BubbleAvatar .padding(.top, 6)
    // The assistant bubble is NOT content-sized: in the reference a one-line
    // answer still fills a fixed 670 of the 736 column. That 66 is
    // `Spacer(minLength: 60)` plus the same 6pt HStack spacing, so the two
    // sides of the transcript are inset by the same rule.
    static constexpr float kAsstInsetR = 66.0f;
    static constexpr float kMetaLineCloseGutter = 30.0f;

    // The wrap width inside an assistant bubble at this column width. ONE
    // function, called by the measure pass and the draw, so the two cannot
    // drift the way two copies of `paneWidth - 34.0f` did.
    // LANES (the reference's TranscriptLane, D122693862): with the column
    // growing to fit its pane, a reply and the reader's question each ran
    // almost its full width, and the agent's work ran exactly as wide as its
    // replies. Each kind of row now keeps to a share of the column, flush to
    // its side: messages at most 80% (the reader's avatar included), tool
    // calls and thinking at most 75%, so the two sides of the conversation
    // always leave open column between them and a run of work ends short of
    // the replies. Whole points: a fractional lane typesets differently.
    static float message_lane(float col) { return std::floor(col * 0.8f); }
    static float work_lane(float col) { return std::floor(col * 0.75f); }
    static float asst_text_w(float paneWidth) {
        const float w = message_lane(paneWidth) - 2.0f * kBubblePadX;
        return w < 40.0f ? 40.0f : w;
    }
    static float asst_bubble_w(float paneWidth) {
        const float w = message_lane(paneWidth);
        return w < 40.0f ? 40.0f : w;
    }

    // The user bubble's box: outer width and the wrap width inside it. Also
    // ONE function for both passes.
    struct UserBox {
        float bubbleW = 0.0f;
        float textW = 0.0f;
    };
    UserBox user_box(const api::Message& m, float paneWidth, bool isLive,
                     int index, AppComponent::StreamPhase phase) {
        // The reader's lane holds the avatar and the bubble.
        float maxW = message_lane(paneWidth) - kAvatarD - kAvatarGap;
        if (maxW < 80.0f) maxW = 80.0f;
        const float maxTextW = maxW - 2.0f * kBubbleCfgPadX;
        // The hug is a pure function of (body, maxTextW), and the body is a
        // pure function of the message — so on a thread that is not streaming
        // it is the same answer every frame, for every message, on-screen or
        // not. Computing it cost a wrap of the whole body plus a text measure
        // per resulting line, and pass 1 asks for EVERY user message in the
        // thread. Live messages skip the memo: their text changes per frame,
        // which is the one case where recomputing is the correct answer.
        const std::string hugKey =
            (m.id.empty() ? ("i" + std::to_string(index)) : m.id) + "|hug" + zoom_key();
        if (!isLive) {
            if (const auto w = render_cache().hug(hugKey, maxTextW,
                                                  text_wrap_width(maxTextW),
                                                  m.text)) {
                hanabi::prof::tick("cache.hug_hit");
                return box_from_text_w(m.attachments.empty()
                                           ? w->text_w
                                           : std::max(w->text_w, 190.0f));
            }
            hanabi::prof::tick("cache.hug_miss");
        }
        const auto& mr = measured(m, maxTextW, isLive, index, phase,
                                  /*rich=*/false);
        // Widest wrapped line, measured with the font that will draw it. The
        // +kLabelInsetX*2 puts back what the label takes off its own rect, so
        // the text cannot re-wrap inside the narrowed box.
        //
        // The lines are taken as BYTE RANGES rather than as strings
        // (src/util/wrap_count.h): this used to be
        // `for (const auto& ln : wrapped_lines(mr.body, maxTextW))`, which
        // built and destroyed one std::string per wrapped line, plus the
        // vector, to produce one float. The ranges are checked line for line
        // against the vendored wrapper in tests/unit/test_wrap_count.cpp, so
        // the widths measured here are the widths of the lines that will be
        // drawn -- including the trailing whitespace on the last line of a
        // paragraph, which has width and which a naive span would drop.
        static std::vector<std::pair<std::size_t, std::size_t>> spans;
        static std::string lineBuf;
        hanabi::text::wrapped_line_spans(
            mr.body, text_wrap_width(maxTextW),
            [](const std::string& s) {
                return afterhours::ui::measure_text_line(
                           s, afterhours::ui::UIComponent::DEFAULT_FONT,
                           theme::type::BODY)
                    .x;
            },
            spans);
        float widest = 0.0f;
        for (const auto& sp : spans) {
            lineBuf.assign(mr.body, sp.first, sp.second - sp.first);
            widest = std::max(widest,
                              theme::text_px(lineBuf, theme::type::BODY));
        }
        const float textW = std::min(maxTextW, widest + 2.0f * kLabelInsetX);
        if (!isLive) {
            // With nothing soft-wrapped, `widest` is the widest hard line and
            // the hug at any wider max width is the same number, capped.
            // Stored without the attachment floor, which the hit re-applies.
            const bool unwrapped = mr.unwrapped;
            render_cache().put_hug(hugKey, m.text, maxTextW, textW, unwrapped,
                                   mr.natural_advance,
                                   widest + 2.0f * kLabelInsetX);
        }
        return box_from_text_w(m.attachments.empty() ? textW
                                                     : std::max(textW, 190.0f));
    }

    // The box the hugged text width implies. One place, so the memoized path
    // and the computed path cannot produce different boxes from the same
    // number.
    static UserBox box_from_text_w(float textW) {
        UserBox box;
        box.textW = textW < 24.0f ? 24.0f : textW;
        box.bubbleW = box.textW + 2.0f * kBubbleCfgPadX;
        return box;
    }

    // Render an assistant body as one wrapped text box PER newline-delimited
    // segment. afterhours' word-wrap splits only on spaces and treats "\n" as a
    // regular character (gap upstream a1b9a4b), so a single box collapses a numbered/bulleted
    // list into a run-on paragraph AND leaves a tall empty gap (the box is sized
    // for N logical lines but the renderer draws far fewer). Splitting on "\n"
    // and giving each segment its own box restores real list breaks + makes the
    // measured height match the render exactly (no gap). A blank segment becomes
    // a small vertical gap (paragraph spacing). Bounded by virtualization — only
    // the visible turns build these per-line boxes.
    // Renders the assistant body one div per newline-segment. When a visible
    // window is supplied (winTop..winBot, in the SAME y-space as bodyStartY —
    // i.e. content-column coordinates), segments fully outside the window are
    // NOT built; instead their height is accumulated into a single spacer div.
    // This is INTRA-message virtualization: a 260-line message off the top of
    // the viewport builds ~0 text entities, not 260. winBot<=winTop disables
    // culling (build everything). The spacer keeps total height exact so the
    // scrollbar and outer virtualization spacer math stay correct.

    // A fenced code block as ONE rounded sunken container (matches the mock's
    // `.block`): a lang-bar header (uppercase language, left) + one mono row per
    // code line, hairline border + vertical margin. Height == code_block_h().
    // Render a markdown table as a real bordered grid: a raised header band +
    // body rows, columns evenly split. `rows[0]` is the header. Height mirrors
    // table_h() so virtualization stays exact.
    void render_table(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const std::vector<std::vector<std::string>>& rows,
                      float textW, const std::vector<hanabi::md_table::Align>& aligns = {},
                      const std::string& tableKey = {}, bool expanded = true) {
        if (rows.empty()) return;
        // Column count = the widest row (ragged rows are padded with blanks).
        size_t nCols = 0;
        for (const auto& r : rows) nCols = std::max(nCols, r.size());
        if (nCols == 0) nCols = 1;
        const auto cap = hanabi::md_table_ops::cap_rows(static_cast<int>(rows.size()), expanded);
        const int nRows = cap.shown;
        const int drawnRows = table_rows_drawn(rows, expanded);
        const float naturalW = hanabi::md_table_ops::natural_width(rows, 6.1f, 16.0f);
        const bool wide = naturalW > textW + 0.5f;
        const float gridW = wide ? naturalW : textW;
        const float colW = gridW / static_cast<float>(nCols);

        auto frame = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(textW),
                                         pixels(table_h(drawnRows) -
                                                2.0f * kTableVMargin)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_overflow(wide ? Overflow::Scroll : Overflow::Visible, Axis::X)
                .with_margin(Margin{.top = pixels(kTableVMargin),
                                    .bottom = pixels(kTableVMargin)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(wide ? "md_table_scroll" : "md_table_frame"));
        auto grid = div(ctx, mk(frame.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(gridW),
                                         pixels(table_h(drawnRows) -
                                                2.0f * kTableVMargin)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::panel_bg())
                .with_border(theme::border(), pixels(1.0f))
                .with_roundness(0.18f)
                .with_debug_name("md_table"));
        grid.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        grid.ent().get<afterhours::HasColor>().skip_hover_override = true;
        if (AppComponent* app = app_singleton();
            app != nullptr && ctx.is_right_click(grid.ent().id))
            app->menuTableRows = rows;
        const auto more_rows_row = [&]() {
            if (cap.hidden <= 0) return;
            auto more = button(ctx, mk(grid.ent(), 1 + nRows * 2 + 1),
                ComponentConfig{}
                    .with_label(hanabi::md_table_ops::more_rows_label(cap.hidden))
                    .with_size(ComponentSize{percent(1.0f), pixels(kTableRowH)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(theme::accent())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_border_top(theme::row_separator(), pixels(1.0f))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_roundness(0.0f)
                    .with_debug_name("md_table_more_rows"));
            if (AppComponent* app = app_singleton(); more && app != nullptr && !tableKey.empty()) {
                app->expandedTables.insert(tableKey);
                model::transcript_ledgers().mark_all_dirty();
            }
        };

        for (int ri = 0; ri < nRows; ++ri) {
            const bool header = (ri == 0);
            auto rowDiv = div(ctx, mk(grid.ent(), 1 + ri * 2),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(kTableRowH)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    // Header band = raised surface; body rows = pane bg. NO
                    // per-row border (stacking 4-sided borders inside the grid's
                    // own border produced the doubled/overhanging lines Gabe
                    // flagged). Structure comes from the outer grid border, a
                    // divider under the header, and thin between-row dividers.
                    .with_custom_background(header ? theme::panel_bg_2()
                                                   : theme::panel_bg())
                    // Thin top divider on body rows after the first, so rows are
                    // legible on light (where the header-fill delta alone is too
                    // subtle to separate rows). Header's own divider is below.
                    .with_border_top(theme::row_separator(),
                                     pixels((ri >= 2) ? 1.0f : 0.0f))
                    .with_roundness(0.0f)
                    .with_debug_name("md_table_row"));
            for (size_t ci = 0; ci < nCols; ++ci) {
                std::string cell =
                    ci < rows[ri].size() ? rows[ri][ci] : std::string();
                // Ellipsize to the column width (~6px/char at ROW size).
                size_t budget = static_cast<size_t>((colW - 16.0f) / 6.1f);
                if (budget < 3) budget = 3;
                div(ctx, mk(rowDiv.ent(), 1 + static_cast<int>(ci)),
                    ComponentConfig{}
                        .with_label(fmtutil::ellipsize(cell, budget))
                        .with_size(ComponentSize{pixels(colW),
                                                 pixels(kTableRowH)})
                        .with_transparent_bg()
                        .with_custom_text_color(header ? theme::text_primary()
                                                       : theme::text_secondary())
                        .with_font_size(header ? theme::type::TABLE_HEADER
                                               : theme::type::TABLE_BODY)
                        .with_font_weight(header ? theme::type::EMPHASIS
                                                 : theme::type::REGULAR)
                        // The separator row's colons (kt-gkph): left, centre
                        // or right per column; left when it says nothing.
                        .with_alignment(hanabi::md_table::at(aligns, ci) == hanabi::md_table::Align::Right
                                            ? TextAlignment::Right
                                            : (hanabi::md_table::at(aligns, ci) == hanabi::md_table::Align::Center
                                                   ? TextAlignment::Center
                                                   : TextAlignment::Left))
                        // No padding: on a label with no children it was a
                        // no-op (afterhours_gaps #85; the label-padding
                        // baseline carried it); the text inset is the label's.
                        .with_roundness(0.0f)
                        .with_debug_name(hanabi::md_table::at(aligns, ci) == hanabi::md_table::Align::Left
                                             ? std::string("md_table_cell")
                                             : (hanabi::md_table::at(aligns, ci) == hanabi::md_table::Align::Right
                                                    ? std::string("md_table_cell_right")
                                                    : std::string("md_table_cell_center"))));
            }
            // Single divider UNDER the header row (separates header from body).
            // row_separator reads on BOTH themes (border() was near-invisible on
            // the light pane); 1.5px so the header band is clearly delimited.
            if (header && nRows > 1) {
                div(ctx, mk(grid.ent(), 2 + ri * 2),
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f), pixels(1.5f)})
                        .with_custom_background(theme::border())
                        .with_roundness(0.0f)
                        .with_debug_name("md_table_hdr_divider"));
            }
        }
        more_rows_row();
    }

    // A syntax token's colour. The one place the scanner's vocabulary meets
    // the palette.
    static theme::Color syntax_color(hanabi::syntax::Tok t) {
        switch (t) {
            case hanabi::syntax::Tok::Keyword: return theme::syntax_keyword();
            case hanabi::syntax::Tok::Type: return theme::syntax_type();
            case hanabi::syntax::Tok::String: return theme::syntax_string();
            case hanabi::syntax::Tok::Comment: return theme::syntax_comment();
            case hanabi::syntax::Tok::Number: return theme::syntax_number();
            case hanabi::syntax::Tok::Punct: return theme::syntax_punct();
            case hanabi::syntax::Tok::Plain: break;
        }
        return theme::syntax_plain();
    }

    // Counts of what was coloured, for the HANABI_SYNTAX_AUDIT caption. Filled
    // by the span builder itself, so what the caption reports is what the draw
    // was handed rather than a second run of the scanner.
    struct SyntaxAudit {
        int kw = 0, ty = 0, str = 0, com = 0, num = 0;
        // No spaces: `assert_ui name text=<value>` splits its arguments on
        // whitespace and cannot be given a value that contains any
        // (afterhours_gaps.md #61), so a spaced caption is unassertable.
        std::string summary() const {
            return "kw" + std::to_string(kw) + "/ty" + std::to_string(ty) +
                   "/str" + std::to_string(str) + "/com" +
                   std::to_string(com) + "/num" + std::to_string(num);
        }
    };

    // Turn the scanner's coloured runs into the renderer's span list, filling
    // the gaps between them with plain code text.
    static std::vector<afterhours::ui::TextSpan> code_spans(
        const std::string& line, const std::vector<hanabi::syntax::Run>& runs,
        SyntaxAudit* audit) {
        std::vector<afterhours::ui::TextSpan> spans;
        size_t at = 0;
        const auto plain = [&](size_t from, size_t to) {
            if (to > from)
                spans.push_back(afterhours::ui::TextSpan{
                    line.substr(from, to - from), theme::syntax_plain()});
        };
        for (const hanabi::syntax::Run& r : runs) {
            if (r.off >= line.size() || r.len == 0) continue;
            plain(at, r.off);
            const size_t len = std::min(r.len, line.size() - r.off);
            spans.push_back(afterhours::ui::TextSpan{line.substr(r.off, len),
                                                     syntax_color(r.tok)});
            if (audit != nullptr) {
                switch (r.tok) {
                    case hanabi::syntax::Tok::Keyword: ++audit->kw; break;
                    case hanabi::syntax::Tok::Type: ++audit->ty; break;
                    case hanabi::syntax::Tok::String: ++audit->str; break;
                    case hanabi::syntax::Tok::Comment: ++audit->com; break;
                    case hanabi::syntax::Tok::Number: ++audit->num; break;
                    default: break;
                }
            }
            at = r.off + len;
        }
        plain(at, line.size());
        return spans;
    }

    // ---- ```chart fences (kt-exwb, the reference's D123317236) -------------
    //
    // A settled ```chart fence whose body parses (ui/chart_spec.h) draws as a
    // chart -- the reference's ChartBlockView: an optional title, a 220pt plot
    // (scaled with the text, 0.7x..2x) with four gridlines and their values,
    // at most eight category labels placed so they never overlap, bars or
    // lines (each later line dashed, alternate series marked with squares,
    // every bar numbered with its series), the axis names, and a legend whose
    // numbers match the marks, so colour never carries a series alone. A fence
    // that does not parse keeps its source and says why above it, as the
    // reference does ("Chart not drawn: ..."). One height function,
    // chart_block_h, sizes both the measure and the draw.
    struct ChartEntry {
        hanabi::chart::Parse parse;
        std::optional<hanabi::chart::Layout> layout;
        std::string summary;
    };
    // Parsed once per body: a transcript redraw does not re-read the JSON. A
    // small LRU, like the reference's memo of 16; an oversized body is
    // refused before it is hashed into it.
    static std::shared_ptr<const ChartEntry> chart_entry(const std::string& body) {
        if (hanabi::chart::detail::utf16_len(body) > hanabi::chart::kMaxSourceUtf16) {
            auto e = std::make_shared<ChartEntry>();
            e->parse = hanabi::chart::parse(body);
            return e;
        }
        static std::unordered_map<std::string, std::shared_ptr<const ChartEntry>> memo;
        static std::deque<std::string> order;
        constexpr std::size_t kLimit = 32;
        if (const auto it = memo.find(body); it != memo.end()) return it->second;
        auto e = std::make_shared<ChartEntry>();
        e->parse = hanabi::chart::parse(body);
        if (e->parse.ok()) {
            e->layout.emplace(*e->parse.spec);
            e->summary = hanabi::chart::summary(*e->parse.spec);
        }
        memo.emplace(body, e);
        order.push_back(body);
        if (order.size() > kLimit) {
            memo.erase(order.front());
            order.pop_front();
        }
        return e;
    }
    // The fence's body, when the fence is a ```chart and is CLOSED. A fence
    // still open is still arriving and is not a chart yet.
    static bool diff_card_applies(const std::string& lang, const std::string& body,
                                  std::size_t from) {
        if (!Settings::get().get_diff_cards()) return false;
        std::string src;
        std::size_t after = 0;
        if (!chart_fence_body(body, from, src, after)) return false;
        if (hanabi::unified_diff::is_lang(lang)) return hanabi::unified_diff::looks_like(src);
        return lang.empty() && hanabi::unified_diff::looks_like(src);
    }
    static bool chart_fence_body(const std::string& body, std::size_t from,
                                 std::string& out, std::size_t& after) {
        out.clear();
        std::size_t p = from;
        while (p <= body.size()) {
            const std::size_t n2 = body.find('\n', p);
            const std::size_t e2 = (n2 == std::string::npos) ? body.size() : n2;
            const std::string cl = body.substr(p, e2 - p);
            if (is_code_fence(cl)) {
                after = (n2 == std::string::npos) ? body.size() : n2 + 1;
                return true;
            }
            if (p != from) out += '\n';
            out += cl;
            if (n2 == std::string::npos) return false;
            p = n2 + 1;
        }
        return false;
    }

    static float chart_scale() {
        return std::min(2.0f, std::max(0.7f, static_cast<float>(text_zoom())));
    }
    static float chart_plot_h() { return std::round(220.0f * chart_scale()); }
    static float chart_title_h() { return std::round(theme::type::SM * 1.5f); }
    static float chart_text_h() { return std::round(theme::type::MICRO * 1.6f); }
    static constexpr float kChartGap = 6.0f;
    static constexpr float kChartPadX = 10.0f;
    static constexpr float kChartPadTop = 4.0f;
    static constexpr float kChartPadBot = 8.0f;
    static constexpr float kChartLegendGap = 12.0f;
    static constexpr float kChartLegendNumGap = 4.0f;

    // The legend: one row, as the reference's HStack -- each item the series
    // number (in its ink) and its name, the names sharing what the row has
    // left so the row never wraps. One row at any width keeps the chart's
    // height a function of the spec and the text size alone.
    struct LegendItem {
        std::size_t series = 0;
        std::string num;
        std::string name;
        float numW = 0.0f;
        float nameW = 0.0f;
    };
    static std::vector<LegendItem> chart_legend(const hanabi::chart::Spec& spec, float innerW) {
        std::vector<LegendItem> items;
        const float px = theme::type::MICRO;
        const float inset2 = 2.0f * afterhours::ui::kTextInset;
        float fixed = 0.0f;
        for (std::size_t i = 0; i < spec.series.size(); ++i) {
            LegendItem it;
            it.series = i;
            it.num = std::to_string(i + 1);
            it.name = hanabi::chart::display_label(spec.series[i].name, 48);
            it.numW = std::ceil(theme::text_px(it.num, px)) + inset2;
            it.nameW = std::ceil(theme::text_px(it.name, px)) + inset2;
            fixed += it.numW + kChartLegendNumGap + (i ? kChartLegendGap : 0.0f);
            items.push_back(std::move(it));
        }
        float names = 0.0f;
        for (const auto& it : items) names += it.nameW;
        const float room = std::max(0.0f, innerW - fixed);
        if (names > room && !items.empty()) {
            // Share the room: no name narrower than its share is cut, and
            // what it leaves goes to the longer ones.
            std::vector<float> w;
            for (const auto& it : items) w.push_back(it.nameW);
            std::vector<std::size_t> order(items.size());
            for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return w[a] < w[b]; });
            float left = room;
            std::size_t remaining = items.size();
            for (const std::size_t i : order) {
                const float share = left / static_cast<float>(remaining);
                items[i].nameW = std::floor(std::min(w[i], share));
                left -= items[i].nameW;
                --remaining;
            }
        }
        return items;
    }

    // THE height of a drawn chart, measure and draw alike.
    static float chart_block_h(const hanabi::chart::Spec& spec) {
        float h = kCodeVMarginTop + kCodeBarH + kChartPadTop;
        if (spec.title) h += chart_title_h() + kChartGap;
        h += chart_plot_h() + kChartGap;
        if (spec.xLabel || spec.yLabel) h += chart_text_h() + kChartGap;
        h += chart_text_h();  // the legend's one row
        h += kChartPadBot + kCodeVMarginBot;
        return h;
    }
    // The line that says why a chart fence did not draw, above its source.
    static float chart_reason_h(const std::string& reason, float textW) {
        return kChartPadTop + static_cast<float>(count_lines("Chart not drawn: " + reason, textW,
                                                             theme::type::SM)) *
                                  std::round(theme::type::SM * 1.4f);
    }

    // The reference's inks, in its order, at their dark-appearance values.
    static theme::Color chart_ink(std::size_t i) {
        static const theme::Color kInks[] = {
            {10, 132, 255, 255}, {255, 159, 10, 255}, {48, 209, 88, 255},  {191, 90, 242, 255},
            {255, 69, 58, 255},  {64, 200, 224, 255}, {255, 55, 95, 255}, {94, 92, 230, 255}};
        return kInks[i % 8];
    }

    // A polyline stroked with an on/off dash, the phase carried across its
    // joints; afterhours draws only solid lines (afterhours_gaps.md #612).
    static void draw_dashed(const std::vector<afterhours::vec2>& pts, float on, float off,
                            float width, theme::Color c) {
        float phase = 0.0f;  // distance into the current on+off period
        for (std::size_t i = 1; i < pts.size(); ++i) {
            const afterhours::vec2 a = pts[i - 1], b = pts[i];
            const float dx = b.x - a.x, dy = b.y - a.y;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len <= 0.0f) continue;
            float t = 0.0f;
            while (t < len) {
                const float period = on + off;
                const float inPeriod = std::fmod(phase, period);
                const bool drawing = inPeriod < on;
                const float left = drawing ? on - inPeriod : period - inPeriod;
                const float step = std::min(left, len - t);
                if (drawing) {
                    const float t0 = t / len, t1 = (t + step) / len;
                    afterhours::draw_line_ex(afterhours::vec2{a.x + dx * t0, a.y + dy * t0},
                                             afterhours::vec2{a.x + dx * t1, a.y + dy * t1}, width, c);
                }
                t += step;
                phase += step;
            }
        }
    }

    // The plot itself: gridlines, their values, the category labels, and the
    // marks. Drawn, not laid out, from the entry the measure parsed.
    static void draw_chart_plot(const ChartEntry& e, RectangleType rc, float scale) {
        if (!e.parse.ok() || !e.layout) return;
        const hanabi::chart::Spec& spec = *e.parse.spec;
        const hanabi::chart::Layout& lay = *e.layout;
        const float tickPx = std::round(9.0f * scale);
        const float left = 52.0f * scale;
        const float top = 16.0f * scale;
        const float width = std::max(1.0f, rc.width - left - 8.0f * scale);
        const float height = std::max(1.0f, rc.height - top - 22.0f * scale);
        const theme::Color muted = theme::text_secondary();
        const theme::Color grid = theme::over(theme::Color{muted.r, muted.g, muted.b, 64}, theme::code_bg());
        const auto X = [&](const std::string& label) {
            return rc.x + left + static_cast<float>(lay.x_fraction(label, spec.mark)) * width;
        };
        const auto Y = [&](double v) {
            return rc.y + top + (1.0f - static_cast<float>(lay.y_fraction(v))) * height;
        };
        for (int tick = 0; tick <= 4; ++tick) {
            const double f = static_cast<double>(tick) / 4.0;
            const float yy = rc.y + top + (1.0f - static_cast<float>(f)) * height;
            afterhours::draw_line_ex(afterhours::vec2{rc.x + left, yy},
                                     afterhours::vec2{rc.x + left + width, yy}, 1.0f, grid);
            const std::string v = hanabi::chart::tick_label(lay.tick_value(f));
            const float w = theme::text_px(v, tickPx);
            afterhours::draw_text(v.c_str(), rc.x + left - 4.0f - w, yy - tickPx * 0.5f, tickPx, muted);
        }
        // Measured, so a long first or last label stays inside the plot and a
        // narrow pane drops labels rather than overlapping them.
        std::vector<hanabi::chart::AxisCandidate> cands;
        std::vector<std::string> texts(lay.labels.size());
        for (const std::size_t i : lay.axis_label_indices()) {
            texts[i] = hanabi::chart::display_label(lay.labels[i], 12);
            cands.push_back({i, X(lay.labels[i]), theme::text_px(texts[i], tickPx)});
        }
        for (const auto& spot : hanabi::chart::place_axis_labels(cands, rc.x, rc.x + rc.width, 4.0 * scale)) {
            const float w = theme::text_px(texts[spot.index], tickPx);
            afterhours::draw_text(texts[spot.index].c_str(), static_cast<float>(spot.x) - w * 0.5f,
                                  rc.y + top + height + 4.0f * scale, tickPx, muted);
        }
        const float band = width / static_cast<float>(std::max<std::size_t>(1, lay.labels.size()));
        const float barW = band * 0.8f / static_cast<float>(std::max<std::size_t>(1, spec.series.size()));
        for (std::size_t si = 0; si < spec.series.size(); ++si) {
            const hanabi::chart::Series& s = spec.series[si];
            const theme::Color ink = chart_ink(si);
            if (spec.mark == hanabi::chart::Mark::Bar) {
                const std::string num = std::to_string(si + 1);
                const float numW = theme::text_px(num, tickPx);
                for (const auto& p : s.points) {
                    const float base = Y(0.0), pos = Y(p.value);
                    const float x0 = X(p.label) - band * 0.4f + static_cast<float>(si) * barW;
                    afterhours::draw_rectangle(
                        RectangleType{x0, std::min(base, pos), barW, std::fabs(base - pos)}, ink);
                    if (barW >= 8.0f * scale)
                        afterhours::draw_text(num.c_str(), x0 + barW * 0.5f - numW * 0.5f,
                                              p.value >= 0.0 ? pos - 2.0f - tickPx : pos + 2.0f, tickPx,
                                              muted);
                }
            } else {
                std::vector<afterhours::vec2> pts;
                pts.reserve(s.points.size());
                for (const auto& p : s.points) pts.push_back(afterhours::vec2{X(p.label), Y(p.value)});
                if (si == 0) {
                    for (std::size_t k = 1; k < pts.size(); ++k)
                        afterhours::draw_line_ex(pts[k - 1], pts[k], 2.0f, ink);
                } else {
                    draw_dashed(pts, static_cast<float>(si + 2) * 2.0f, 3.0f, 2.0f, ink);
                }
                const float r = 2.5f * scale;
                for (const auto& pt : pts) {
                    if (si % 2 == 0)
                        afterhours::draw_circle_v(pt, r, ink);
                    else
                        afterhours::draw_rectangle(RectangleType{pt.x - r, pt.y - r, 2.0f * r, 2.0f * r}, ink);
                }
            }
        }
    }

    void render_chart_block(UIContext<InputAction>& ctx, Entity& parent, int id,
                            const std::shared_ptr<const ChartEntry>& entry,
                            const std::string& lang, const std::string& source,
                            float textW) {
        const hanabi::chart::Spec& spec = *entry->parse.spec;
        const float innerW = std::max(40.0f, textW - 2.0f * kChartPadX);
        const float blockH = chart_block_h(spec);
        auto block = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(blockH - kCodeVMarginTop - kCodeVMarginBot)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(kCodeVMarginTop), .bottom = pixels(kCodeVMarginBot)})
                .with_custom_background(theme::code_bg())
                .with_corner_radius(8.0f)
                .with_debug_name("chart_block"));
        // The fence's own header: its language, and Copy for the JSON.
        auto bar = div(ctx, mk(block.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kCodeBarH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(10), .left = pixels(12)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("chart_block_bar"));
        const float copyW = 42.0f;
        div(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_label(lang)
                .with_size(ComponentSize{pixels(std::max(0.0f, textW - 22.0f - copyW)), pixels(14)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_letter_spacing(0.8f)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("chart_block_lang"));
        const std::string ckey = "chart:" + std::to_string(id);
        const bool copied = recently_copied(ckey);
        const bool show = copied || ctx.mouse_was_in_subtree(block.ent().id);
        auto copy = button(ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_label(show ? (copied ? "Copied" : "Copy") : " ")
                .with_size(ComponentSize{pixels(copyW), pixels(15)})
                .with_custom_background(show ? theme::panel_bg_2() : theme::code_bg())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(copied ? theme::status_active() : theme::text_secondary())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.35f)
                .with_debug_name("chart_block_copy"));
        hanabi::a11y::set_name(copy.ent(), "Copy the chart's JSON");
        if (copy) {
            hanabi::clipboard::set_text(source);
            hanabi::test_hooks::record_clipboard_text(source);
            record_copied(ckey);
        }
        auto body = div(ctx, mk(block.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(kChartPadTop), .right = pixels(kChartPadX),
                                      .bottom = pixels(kChartPadBot), .left = pixels(kChartPadX)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("chart_block_body"));
        int key = 1;
        if (spec.title)
            div(ctx, mk(body.ent(), key++),
                ComponentConfig{}
                    .with_label(hanabi::chart::display_label(*spec.title))
                    .with_size(ComponentSize{pixels(innerW), pixels(chart_title_h())})
                    .with_margin(Margin{.bottom = pixels(kChartGap)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("chart_title"));
        const float scale = chart_scale();
        std::shared_ptr<const ChartEntry> held = entry;
        auto plot = div(ctx, mk(body.ent(), key++),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(innerW), pixels(chart_plot_h())})
                .with_margin(Margin{.bottom = pixels(kChartGap)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([held, scale](RectangleType rc) { draw_chart_plot(*held, rc, scale); })
                .with_debug_name("chart_plot"));
        hanabi::a11y::set_name(plot.ent(), entry->summary);
        if (spec.xLabel || spec.yLabel) {
            auto axis = div(ctx, mk(body.ent(), key++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(innerW), pixels(chart_text_h())})
                    .with_margin(Margin{.bottom = pixels(kChartGap)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("chart_axes"));
            const float half = std::floor(innerW * 0.5f);
            div(ctx, mk(axis.ent(), 1),
                ComponentConfig{}
                    .with_label(spec.yLabel ? hanabi::chart::display_label(*spec.yLabel) : " ")
                    .with_size(ComponentSize{pixels(half), pixels(chart_text_h())})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("chart_y_label"));
            div(ctx, mk(axis.ent(), 2),
                ComponentConfig{}
                    .with_label(spec.xLabel ? hanabi::chart::display_label(*spec.xLabel) : " ")
                    .with_size(ComponentSize{pixels(innerW - half), pixels(chart_text_h())})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Right)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("chart_x_label"));
        }
        const auto items = chart_legend(spec, innerW);
        auto row = div(ctx, mk(body.ent(), 100),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(innerW), pixels(chart_text_h())})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("chart_legend"));
        int k = 1;
        for (std::size_t ii = 0; ii < items.size(); ++ii) {
            const LegendItem& it = items[ii];
            div(ctx, mk(row.ent(), k++),
                ComponentConfig{}
                    .with_label(it.num)
                    .with_size(ComponentSize{pixels(it.numW), pixels(chart_text_h())})
                    .with_margin(Margin{.left = pixels(ii == 0 ? 0.0f : kChartLegendGap),
                                        .right = pixels(kChartLegendNumGap)})
                    .with_transparent_bg()
                    .with_custom_text_color(chart_ink(it.series))
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("chart_legend_num"));
            div(ctx, mk(row.ent(), k++),
                ComponentConfig{}
                    .with_label(it.name)
                    .with_size(ComponentSize{pixels(it.nameW), pixels(chart_text_h())})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("chart_legend_name"));
        }
    }

    void render_chart_reason(UIContext<InputAction>& ctx, Entity& parent, int id,
                             const std::string& reason, float textW) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label("Chart not drawn: " + reason)
                .with_size(ComponentSize{percent(1.0f), pixels(chart_reason_h(reason, textW) - kChartPadTop)})
                .with_margin(Margin{.top = pixels(kChartPadTop)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("chart_reason"));
    }

    void render_code_block(UIContext<InputAction>& ctx, Entity& parent, int id,
                           const std::string& lang,
                           const std::vector<std::string>& lines,
                           float blockW = 0.0f,
                           const std::vector<unsigned char>* starts = nullptr,
                           const std::vector<hanabi::unified_diff::Kind>* tints = nullptr) {
        const int n = lines.empty() ? 1 : static_cast<int>(lines.size());
        const bool diffCard = tints != nullptr;
        auto block = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{
                    percent(1.0f),
                    pixels(code_block_h(n, !lang.empty()) - kCodeVMarginTop -
                           kCodeVMarginBot)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(kCodeVMarginTop),
                                    .bottom = pixels(kCodeVMarginBot)})
                // TRANSPARENT, and no border. The reference's fence is not a
                // panel: measured row by row, its dark surface is per LINE,
                // and the two lines are not the same width -- the long error
                // line's chip runs x384..1018 and the "exit 65" line's runs
                // x374..435, in the same block. 1018 is the bubble's own inner
                // edge, so the first chip is FULL WIDTH and only the last one
                // hugs its words. See kCodeChipFullWidth below for why that is
                // a rule and not an accident.
                //
                // A panel here was wrong twice over: it painted window_bg,
                // which punched a hole clean through the bubble behind it, and
                // it painted the full rectangle where the reference paints
                // only behind the words. The hole was invisible to the parity
                // metric -- window_bg (23,23,35) is within tolerance of the
                // bubble's (33,33,54) -- and plainly visible to a reader.
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(diffCard ? "diff_card" : "code_block"));
        // Lang bar: uppercase language label on a slightly-raised strip with a
        // hairline bottom divider.
        //
        // The label is drawn only when the fence DECLARED a language. A bare
        // ``` fence used to be captioned "CODE", which is the renderer telling
        // the reader what they can already see, in the one place a code block
        // has nothing to say: Puffin's `CodeBlockView.header` emits its label
        // `if !lang.isEmpty` and nothing otherwise, and `ref/02_thread.png`'s
        // fence — a bare one — carries no caption at all. The strip itself
        // stays, because the copy affordance lives in it and Puffin's header
        // holds its own height for the same reason.
        // The bar exists only for a LANGUAGE, and when there is none it is not
        // emitted AT ALL -- not even at zero height.
        //
        // A zero-height div still paints its border, and this one's was
        // `border_bottom(code_bg(), 1)`. That drew a 1px rule of the fence's
        // own dark colour clean across the bubble at y190, above a block whose
        // reference has nothing there: 656 pixels of surface the reference
        // does not draw. It survived a rebuild that set out to remove exactly
        // this strip, because that change removed the bar's CHILDREN and left
        // the bar. The structural metric could not see it either -- a single
        // row of (19,19,27) on (33,33,54) is 14/255, and the 0.8px blur takes
        // it under the 12/255 tolerance before the comparison happens. It is
        // visible to a reader and invisible to the score, which is the trap
        // REFERENCE.md names from the other side.
        Entity* barEnt = nullptr;
        if (!lang.empty()) {
        auto bar = div(ctx, mk(block.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kCodeBarH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(10), .left = pixels(12)})
                .with_custom_background(theme::panel_bg())
                .with_border_bottom(theme::border(), pixels(1))
                .with_roundness(0.0f)
                .with_debug_name("code_block_bar"));
        barEnt = &bar.ent();
        div(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_label(lang)
                .with_size(ComponentSize{pixels(diffCard ? 260 : 120), pixels(14)})
                .with_transparent_bg()
                .with_custom_text_color(diffCard ? theme::text_secondary() : theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_letter_spacing(diffCard ? 0.0f : 0.8f)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name(diffCard ? "diff_card_title" : "code_block_lang"));
        // Copy button (right of the lang label): copies the whole block to the
        // clipboard (mock's `.copy`). A spacer pushes it flush-right (no
        // flex-grow — gap #18 — so size the lang label fixed + a flexer).
        {
            // Compute the spacer width EXPLICITLY (afterhours has no flex-grow —
            // gap #18 — so a percent(1.0) spacer in a NoWrap row resolves to the
            // FULL parent width and overflows, flooding the log). Bar content
            // box = blockW - (left 12 + right 10) pad; minus the 120px lang
            // label and the copyW button = the spacer that pins Copy flush-right.
            const float copyW = 42.0f;
            // The test-only audit caption sits after Copy, so the spacer has
            // to give up its width — a child that overflows a NoWrap row warns
            // every frame, and that spam is a real cost even in a test build.
            const float auditW =
                hanabi::test_hooks::syntax_audit() ? 110.0f : 0.0f;
            const float barContent = (blockW > 0.0f ? blockW : 698.0f) - 22.0f;
            float spacerW = barContent - 120.0f - copyW - auditW;
            if (spacerW < 0.0f) spacerW = 0.0f;
            div(ctx, mk(bar.ent(), 2),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(spacerW), pixels(14)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("code_bar_spacer"));
            // Same in-place confirmation as a message's Copy: a press that
            // changes nothing on screen reads as a press that did nothing.
            //
            // Quiet at rest. Puffin's is the same affordance under the same
            // rule — `CopyAffordance.opacity(hovering:focused:copied:)` is 0
            // until the pointer arrives — and a fence in `ref/02_thread.png`
            // shows nothing in that corner. The element is still emitted, so
            // the strip's width arithmetic below does not move when the
            // pointer does; only its label is.
            const std::string ckey = "code:" + std::to_string(id);
            const bool ccopied = recently_copied(ckey);
            const bool cshow = ccopied ||
                               ctx.mouse_was_in_subtree(block.ent().id);
            auto copy = button(ctx, mk(bar.ent(), 3),
                ComponentConfig{}
                    .with_label(cshow ? (ccopied ? "Copied" : "Copy") : " ")
                    .with_size(ComponentSize{pixels(copyW), pixels(15)})
                    .with_custom_background(cshow ? theme::panel_bg_2()
                                                  : theme::panel_bg())
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(ccopied ? theme::status_active()
                                                    : theme::text_secondary())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.35f)
                    .with_debug_name("code_block_copy"));
            if (copy) {
                std::string joined;
                // Wrapped rows rejoin without a newline: what is copied is
                // the code as written, not as wrapped.
                for (size_t k = 0; k < lines.size(); ++k) {
                    joined += lines[k];
                    const bool nextStarts =
                        starts == nullptr || k + 1 >= starts->size() || (*starts)[k + 1] != 0;
                    if (k + 1 < lines.size() && nextStarts) joined += "\n";
                }
                hanabi::clipboard::set_text(joined);
                hanabi::test_hooks::record_clipboard_text(joined);
                record_copied(ckey);
            }
        }
        }  // if (!lang.empty()) -- the whole bar
        // Code body: mono rows, no wrap (pre-formatted).
        //
        // The right padding is kLabelInsetX, not a design number: the block's
        // own box overhangs the bubble's visual inner edge by exactly that,
        // because kBubbleCfgPadX gives back the inset afterhours takes off a
        // label's rect. Spending it here puts a full-width chip's right edge
        // on x1018, which is where the reference's is.
        auto body = div(ctx, mk(block.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(kCodePadVTop),
                                      .right = pixels(kLabelInsetX),
                                      .bottom = pixels(kCodePadVBot),
                                      .left = pixels(12)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("code_block_body"));
        int li = 0;
        // Colouring runs down the block, not per line: a block comment and a
        // Python docstring both carry across lines, so the scanner's state is
        // threaded through the loop and reset here, at the opening fence.
        const hanabi::syntax::Lang slang = hanabi::syntax::lang_from_tag(lang);
        hanabi::syntax::State sstate;
        SyntaxAudit audit;
        for (const auto& cl : lines) {
            const std::string shown = cl.empty() ? " " : cl;
            // 12px mono in the plain text colour, both Puffin's:
            // `SyntaxHighlighter.highlight` sets `monospacedSystemFont(ofSize:
            // (12.0 * scale))` and paints unmatched code in `palette.plain`,
            // which is #E6EDF3 on the dark theme — hanabi's text_primary is
            // (224,224,230), the same near-white. This used to be 11px in
            // text_secondary (142,142,154), a grey meant for captions: beside
            // the reference the block read as a footnote rather than as the
            // evidence the answer is quoting.
            //
            // Only the COLOUR of that pair is visible: 11 and 12 render
            // identically here, and so do 13 and 14 — the requested size
            // lands in buckets somewhere below this call, measured on this
            // very line and written up in docs/visual-parity/FRICTION_LOG.md
            // (Transcript fixture). The 12 is kept because it is Puffin's
            // number and the next person to widen this type needs to know
            // that 1px is not a step.
            // The chip's WIDTH is not "hug the words" -- that is only true of
            // the LAST line. In the reference the two lines of one fence carry
            // chips of x384..1018 and x374..435: the first runs to the
            // bubble's own inner edge and the second stops after "65". The
            // rule behind it is TextKit's, and it is visible in the fixture:
            // the fence's text is "error: ...\nexit 65", so line one is
            // terminated by a newline and line two is not, and a background
            // attribute drawn over a line fragment is stretched to the
            // container's trailing edge by that newline glyph. Every line but
            // the last is therefore full width.
            //
            // hanabi has no line fragments, so it states the rule directly.
            // This is worth 12,053 diff pixels on `main` -- a third of the
            // whole region -- because a chip that hugs a 53-character mono
            // line is 276px against the reference's 635 and gets the
            // difference wrong twenty-one rows deep.
            const bool lastLine = (li + 1 == static_cast<int>(lines.size()));
            const float chipW =
                std::ceil(theme::text_px_mono(shown.c_str(), theme::type::MD)) +
                2.0f * kCodeChipPadX;
            const hanabi::unified_diff::Kind tint =
                (tints != nullptr && static_cast<std::size_t>(li) < tints->size())
                    ? (*tints)[static_cast<std::size_t>(li)]
                    : hanabi::unified_diff::Kind::Context;
            const theme::Color lineInk =
                !diffCard ? theme::text_primary()
                : tint == hanabi::unified_diff::Kind::Added ? theme::status_review()
                : tint == hanabi::unified_diff::Kind::Removed ? theme::status_blocked()
                : tint == hanabi::unified_diff::Kind::Hunk ? theme::accent()
                : tint == hanabi::unified_diff::Kind::Context ? theme::text_primary()
                                                              : theme::text_secondary();
            auto cfg =
                ComponentConfig{}
                    .with_label(shown)
                    .with_size(ComponentSize{
                        lastLine ? pixels(chipW) : percent(1.0f),
                        pixels(code_line_pitch())})
                    .with_custom_background(theme::code_bg())
                    .with_custom_text_color(lineInk)
                    .with_font("mono", theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(!diffCard ? "code_block_line"
                                     : tint == hanabi::unified_diff::Kind::Added ? "diff_line_added"
                                     : tint == hanabi::unified_diff::Kind::Removed ? "diff_line_removed"
                                     : tint == hanabi::unified_diff::Kind::Hunk ? "diff_line_hunk"
                                                                                : "diff_line");
            // The spans re-say the whole line, plain parts included: the
            // renderer draws the runs INSTEAD of the label, so a gap between
            // two coloured runs would be a hole in the code.
            const std::vector<hanabi::syntax::Run> runs =
                (cl.empty() || liveBody_ || diffCard) ? std::vector<hanabi::syntax::Run>{}
                                                      : hanabi::syntax::scan(slang, cl, sstate);
            if (!runs.empty())
                cfg = cfg.with_styled_label(code_spans(shown, runs, &audit));
            // A code line is selectable like a prose line (kt-pgws: the
            // reference quotes code into chat, and Hanabi's existing chip
            // can too once the line itself is selectable). The
            // drag-select machinery (text_select) keys off the element, and
            // the composer chip then quotes the run as a fenced block
            // (selection_quote). One rendered line only -- a wrapped row
            // selects its own fragment, the same single-element scope
            // text_select documents for prose.
            //
            // The band normally paints in on_draw_bg, behind the glyphs --
            // but this element's own fill is the opaque code chip, drawn
            // after on_draw_bg, and it would cover the band whole. So on
            // the line that owns the selection the chip is painted by the
            // bg callback itself (chip first, band over it, glyphs last)
            // and the element fill goes transparent for that frame.
            const auto ep = mk(body.ent(), 1 + li);
            Entity& lineEnt = ep.first.get();
            auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
            ld.text = shown;
            ld.query.clear();
            ld.findOffsets.clear();
            ld.links.clear();
            ld.id = lineEnt.id;
            ecs::LineDrawState* ldp = &ld;
            const bool ownsSelection =
                hanabi::text_select::state().owner == lineEnt.id &&
                hanabi::text_select::state().has_range();
            if (ownsSelection) cfg = cfg.with_transparent_bg();
            cfg = cfg.with_on_draw_bg([ldp, ownsSelection](RectangleType r) {
                if (ownsSelection)
                    afterhours::draw_rectangle_rounded(r, 0.0f, 6,
                                                       theme::code_bg());
                hanabi::text_select::draw(ldp->id, r, ldp->text,
                                          theme::type::MD);
            });
            auto lineEl = div(ctx, ep, cfg);
            selectable_text(ctx, lineEl.ent(), shown, theme::type::MD);
            ++li;
        }
        // Test-only (HANABI_SYNTAX_AUDIT=1): what was actually coloured, in the
        // lang bar, because a script can read a label and never a colour. An
        // unlabelled fence has no bar to put it in and no test asks for one.
        if (barEnt != nullptr && hanabi::test_hooks::syntax_audit())
            div(ctx, mk(*barEnt, 4),
                ComponentConfig{}
                    .with_label(audit.summary())
                    .with_size(ComponentSize{children(), pixels(14)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("code_block_audit_" +
                                     (lang.empty() ? "CODE" : lang)));
    }

    // "In progress / thinking" indicator: a pulsing accent dot + a muted label
    // + an elapsed timer, shown on a live assistant turn while it's THINKING
    // (before any tokens stream). Matches the reference Gabe shared (a soft
    // glowing dot beside "Laying the groundwork · 32s"). The status word is
    // "Thinking…" (a backend free-text step label like "Laying the groundwork"
    // needs a status SSE field we don't parse yet — logged as an API ask); the
    // dot pulse + elapsed timer are fully client-side.
    //
    // WHAT IT IS ANCHORED TO, which is the whole of its geometry: this row is
    // the PLACEHOLDER for the assistant's first line of prose. render_rich_body
    // replaces it the instant a token arrives, so anything about it that does
    // not match that line is a jump the eye catches. Two consequences, and
    // neither is a tuned constant:
    //
    //   * its height is body_text_h(1) -- one wrapped line -- not a round 24.
    //   * its content starts on the TEXT column, which is kLabelInsetX inside
    //     the bubble's own content box and not on it. kBubbleCfgPadX is
    //     deliberately 6 short of the 13px the design wants (kBubblePadX)
    //     because afterhours adds that 6 back when it draws a LABEL into an
    //     element's rect and adds nothing at all for a custom draw. So a text
    //     child of this bubble lands at 13 and a drawn child lands at 7, and
    //     the dot was drawing into the bubble's left padding: measured on the
    //     parity capture its ink ran x=372..383 where every line of assistant
    //     prose above it began at x=374. Padding here (not a margin -- a
    //     percent-sized child plus a margin is the overflow this branch just
    //     fixed one pane over) puts the row's children on the text column.
    static constexpr float kDotInk = 14.0f;    // the halo's own max diameter
    static constexpr float kDotLabelGap = 8.0f;  // dot ink -> first glyph
    void render_thinking_indicator(UIContext<InputAction>& ctx, Entity& parent,
                                   AppComponent* app) {
        // Elapsed seconds since the turn began. During a headless capture the
        // clock is frozen, so this subtracts two readings of the same instant
        // and the photographed number is the one the demo asked for.
        long elapsed = 0;
        if (app && app->streamStartedAt > 0) {
            long now = static_cast<long>(capture_clock::now());
            elapsed = now - app->streamStartedAt;
            if (elapsed < 0) elapsed = 0;
        }
        std::string timer = std::to_string(elapsed) + "s";

        auto row = div(ctx, mk(parent, 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(body_text_h(1))})
                .with_padding(Padding{.left = pixels(kLabelInsetX)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("thinking_row"));

        // Pulsing dot: a filled accent circle whose radius eases up/down with a
        // sine of wall-clock time, plus a fainter halo — a soft "breathing"
        // glow.
        //
        // The slot is the INK and not a round number, so where the dot starts
        // is arithmetic rather than something to measure off a screenshot: the
        // halo's radius peaks at 5 + 2 = 7, so its widest is kDotInk across,
        // and a circle centred in a kDotInk box fills that box exactly. The
        // dot's leftmost lit pixel is therefore the row's content origin,
        // which is the text column. An 18px slot put it 2px inside instead --
        // gap #114's problem (a drawing's ink extent is not its box) solved
        // the only way it can be, by making the box the ink.
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(kDotInk), pixels(kDotInk)})
                .with_transparent_bg()
                // The gap the eye sees is dot-ink to first glyph; the label's
                // own rect already spends kLabelInsetX of it before its first
                // glyph, so the margin is what is left. Same idiom as the
                // composer meter's "10 ... less the 5 the effort run's box
                // already carries".
                .with_margin(Margin{
                    .right = pixels(kDotLabelGap - kLabelInsetX)})
                .with_on_draw_fg([](RectangleType r) {
                    const float cx = r.x + r.width * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    const double t = capture_clock::anim_time(
                        afterhours::graphics::get_time());
                    // 0..1 breathing factor (~1.4s period).
                    const float p = 0.5f + 0.5f * static_cast<float>(
                                                std::sin(t * 4.5));
                    theme::Color accent = theme::accent();
                    // Faint halo (bigger, low-ish intensity) — pre-blended over
                    // the pane bg since fills can't alpha-blend (gap #13).
                    theme::Color halo =
                        theme::over(theme::Color{accent.r, accent.g, accent.b,
                                                 static_cast<unsigned char>(
                                                     40 + 40 * p)},
                                    theme::panel_bg());
                    afterhours::draw_circle_v({cx, cy}, 5.0f + 2.0f * p, halo);
                    // Core dot.
                    afterhours::draw_circle_v({cx, cy}, 3.4f, accent);
                })
                .with_debug_name("thinking_dot"));

        // Label — muted, reads as "working". (Kept as one label; afterhours has
        // no italic variant here — the muted color + the pulsing dot carry the
        // "in progress" feel.)
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label("Thinking\xe2\x80\xa6")
                // kLinePitch, so the placeholder's text box is the box the
                // line it stands in for will have.
                .with_size(ComponentSize{children(), pixels(line_pitch())})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::BODY)
                .with_alignment(TextAlignment::Left)
                .with_margin(Margin{.right = pixels(8)})
                .with_roundness(0.0f)
                .with_debug_name("thinking_label"));

        // Elapsed timer — fainter, trailing.
        div(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(timer)
                .with_size(ComponentSize{children(), pixels(line_pitch())})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("thinking_timer"));
    }

    // Draw one markdown heading: a leading gap, then the text row at its
    // level's size in the accent colour. Height comes from heading_seg_h_for
    // — the same call the measure pass makes — and is split between the two
    // elements here, so what this builds occupies exactly what was measured.
    void render_heading(UIContext<InputAction>& ctx, Entity& parent, int seg,
                        int level, const std::string& text, float blockH,
                        const std::string& findQuery, int messageIndex,
                        std::size_t findLine) {
        div(ctx, mk(parent, 20000 + seg),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(heading_gap_top(level))})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("md_heading_gap"));
        const float fontPx = heading_font(level);
        const float rowH = blockH - heading_gap_top(level);
        auto cfg = ComponentConfig{}
                       .with_label(text)
                       .with_size(ComponentSize{percent(1.0f), pixels(rowH)})
                       .with_transparent_bg()
                       .with_custom_text_color(theme::accent())
                       .with_font_size(fontPx)
                       .with_font_weight(level <= 2
                                             ? afterhours::colors::FontWeight::Bold
                                             : theme::type::EMPHASIS)
                       .with_text_overflow(TextOverflow::Wrap)
                       .with_alignment(TextAlignment::Left)
                       .with_roundness(0.0f)
                       .with_debug_name("md_h" + std::to_string(level));
        const auto ep = mk(parent, 100 + seg);
        Entity& headingEnt = ep.first.get();
        auto& ld = headingEnt.addComponentIfMissing<ecs::LineDrawState>();
        ld.text = text;
        ld.query = findQuery;
        if (const auto* hits = paint_offsets_for(messageIndex, findLine))
            ld.findOffsets = *hits;
        else
            ld.findOffsets.clear();
        ld.id = headingEnt.id;
        ecs::LineDrawState* ldp = &ld;
        cfg = cfg.with_on_draw_bg([ldp, fontPx](RectangleType r) {
            hanabi::text_select::draw(ldp->id, r, ldp->text, fontPx);
            if (!ldp->query.empty())
                hanabi::find_highlight::draw(r, ldp->text, ldp->query, fontPx,
                                             &ldp->findOffsets);
        });
        auto el = div(ctx, ep, cfg);
        selectable_text(ctx, el.ent(), text, fontPx);
    }

    // The picture (a file on this Mac) or the chip that stands in for it --
    // never the bare alt text, which a reader could not tell from prose.
    void render_md_image(UIContext<InputAction>& ctx, Entity& parent, int id,
                         const hanabi::md_image::Image& im, float textW, float blockH) {
        const auto t = md_image_target(im);
        if (t.kind == hanabi::md_image::Kind::Local && hanabi::inline_image::available(t.where)) {
            const std::string path = t.where;
            const float imgH = blockH - 12.0f;
            auto img = div(ctx, mk(parent, id),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(textW), pixels(imgH)})
                    .with_margin(Margin{.top = pixels(6), .bottom = pixels(6)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_on_draw_fg([path, textW, imgH](RectangleType r) {
                        hanabi::inline_image::draw(path, r.x, r.y, textW, imgH);
                    })
                    .with_debug_name("md_image"));
            // A click opens the picture in the app's own viewer, full size,
            // not the browser (the reference's D123319957, kt-5uml) -- the
            // same viewer an artifact picture opens in.
            img.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
            if (img.ent().get<afterhours::ui::HasClickListener>().down) {
                if (AppComponent* app = app_singleton()) {
                    if (app->viewerImagePath.empty()) {
                        app->viewerFocusBefore = hanabi::native_menu::viewer_focus_before(
                            static_cast<long long>(ctx.focus_id), static_cast<long long>(img.ent().id),
                            app->focusBeforeLastPress);
                        app->viewerOpenerEntity = static_cast<long long>(img.ent().id);
                    }
                    app->viewerImagePath = path;
                    app->viewerImageName = hanabi::md_image::name(im);
                }
            }
            return;
        }
        const std::string label = hanabi::md_image::chip_label(im, t.kind, t.where, md_web_base());
        const float chipW = std::min(textW, theme::text_px(label, theme::type::SM) + 28.0f);
        // A fresh config per call: div MOVES the one it is handed.
        const auto chip = [&]() {
            return ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(chipW), pixels(kMdImageChipH)})
                .with_margin(Margin{.top = pixels(4), .bottom = pixels(4)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.25f)
                .with_debug_name("md_image_chip");
        };
        if (t.kind == hanabi::md_image::Kind::None) {
            div(ctx, mk(parent, id), chip());
            return;
        }
        if (button(ctx, mk(parent, id),
                   chip().with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_click_activation(ClickActivationMode::Press))) {
            hanabi::links::open(t.where);
            if (AppComponent* app = app_singleton())
                app->raise_toast("Opened " + hanabi::md_image::name(im), "", AppComponent::ToastUndo::None);
        }
    }

    void render_rich_body(UIContext<InputAction>& ctx, Entity& parent,
                          const std::string& shownIn, float textW,
                          float winTop = 0.0f, float winBot = -1.0f,
                          float bodyStartY = 0.0f,
                          const std::string& findQuery = std::string(),
                          int messageIndex = -1) {
        std::string gapped;
        const std::string& shown = hanabi::md::list_gapped(shownIn, gapped);
        // The find text arrives from the caller, which is the only level that
        // knows WHICH message this body belongs to — and therefore whether an
        // operator has excluded it from the search.
        const bool cull = winBot > winTop;
        size_t start = 0;
        int seg = 0;
        std::size_t findLine = 0;
        float y = bodyStartY;         // running content-y of this segment's top
        float pending = 0.0f;         // accumulated off-window height to flush
        auto flush = [&](int tag) {
            if (pending <= 0.0f) return;
            div(ctx, mk(parent, 100 + tag),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(pending)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("asst_body_spacer"));
            pending = 0.0f;
        };
        const float probeStartY = bodyStartY;
        bool prevProse = false;
        int tableSeg = 0;
        while (start <= shown.size()) {
            size_t nl = shown.find('\n', start);
            size_t end = (nl == std::string::npos) ? shown.size() : nl;
            std::string line = shown.substr(start, end - start);
            // Mirrors rich_body_h: the room between two lines of a paragraph.
            const bool afterProse = prevProse;
            prevProse = false;

            // ---- Markdown table: ONE atomic segment (grid render) ----------
            if (is_table_start(shown, start)) {
                std::vector<std::vector<std::string>> rows;
                std::vector<hanabi::md_table::Align> aligns;
                size_t p = scan_table(shown, start, &rows, &aligns);
                const std::string tkey = table_key(rows, tableSeg++);
                const bool expanded = app_singleton() != nullptr &&
                                      app_singleton()->expandedTables.count(tkey) != 0;
                const float blockH = table_h(table_rows_drawn(rows, expanded));
                const float segTop = y;
                const float segBot = y + blockH;
                y = segBot;
                const bool visible =
                    !cull || (segBot >= winTop && segTop <= winBot);
                if (!visible) {
                    pending += blockH;
                } else {
                    flush(9000 + seg);
                    {
                        const hanabi::prof::Scope _t("render.block.table");
                        render_table(ctx, parent, 100 + seg, rows, textW, aligns, tkey, expanded);
                    }
                }
                ++seg;
                start = p;
                continue;
            }

            // ---- Display math: ONE atomic segment (centred block) ---------
            if (!is_code_fence(line)) {
                if (const auto math = hanabi::display_math::block_at(shown, start)) {
                    bool typeset = false;
                    const std::vector<std::string> drawn = display_math_drawn(math->source, &typeset);
                    const float blockH = display_math_h(static_cast<int>(drawn.size()));
                    const float segTop = y;
                    const float segBot = y + blockH;
                    y = segBot;
                    const bool visible = !cull || (segBot >= winTop && segTop <= winBot);
                    if (!visible) {
                        pending += blockH;
                    } else {
                        flush(9000 + seg);
                        render_display_math(ctx, parent, seg, drawn, typeset, findQuery,
                                            messageIndex, findLine);
                    }
                    findLine += drawn.size();
                    ++seg;
                    start = math->after;
                    continue;
                }
            }

            // ---- Fenced code block: ONE atomic segment (container) ----------
            if (is_code_fence(line)) {
                const std::string lang = fence_lang(line);
                // ```chart: drawn as a chart when it is closed and parses
                // (kt-exwb); otherwise its source, under the reason.
                std::string chartReason;
                if (hanabi::chart::is_chart_lang(lang)) {
                    std::string src;
                    std::size_t after = 0;
                    const std::size_t from = (nl == std::string::npos) ? shown.size() : nl + 1;
                    if (chart_fence_body(shown, from, src, after)) {
                        const auto ce = chart_entry(src);
                        if (ce->parse.ok()) {
                            const float blockH = chart_block_h(*ce->parse.spec);
                            const float segTop = y;
                            const float segBot = y + blockH;
                            y = segBot;
                            const bool visible = !cull || (segBot >= winTop && segTop <= winBot);
                            if (!visible) {
                                pending += blockH;
                            } else {
                                flush(9000 + seg);
                                render_chart_block(ctx, parent, 100 + seg, ce, lang, src, textW);
                            }
                            ++seg;
                            start = after;
                            continue;
                        }
                        chartReason = ce->parse.failure;
                    }
                }
                std::vector<std::string> codeLines;
                std::vector<unsigned char> codeStarts;  // 1 = a source line starts here
                std::vector<hanabi::unified_diff::Kind> diffTints;
                std::optional<hanabi::unified_diff::Parse> diffParse;
                size_t p = (nl == std::string::npos) ? shown.size() : nl + 1;
                if (diff_card_applies(lang, shown, p)) {
                    std::string src;
                    std::size_t after = 0;
                    chart_fence_body(shown, p, src, after);
                    diffParse = hanabi::unified_diff::parse(src);
                    if (!diffParse->ok) diffParse.reset();
                }
                std::size_t diffLineIndex = 0;
                while (p <= shown.size()) {
                    size_t n2 = shown.find('\n', p);
                    size_t e2 = (n2 == std::string::npos) ? shown.size() : n2;
                    std::string cl = shown.substr(p, e2 - p);
                    if (is_code_fence(cl)) {  // closing fence
                        p = (n2 == std::string::npos) ? shown.size() : n2 + 1;
                        break;
                    }
                    // Tabs -> 2 spaces for stable columns (pre-formatted).
                    for (size_t t = cl.find('\t'); t != std::string::npos;
                         t = cl.find('\t', t))
                        cl.replace(t, 1, "  ");
                    // A long line wraps between tokens (code_wrap.h); the
                    // copy button still copies the source lines.
                    const auto pieces = hanabi::code_wrap::wrap(cl, code_cols(textW));
                    const hanabi::unified_diff::Kind tint =
                        diffParse && diffLineIndex < diffParse->lines.size()
                            ? diffParse->lines[diffLineIndex].kind
                            : hanabi::unified_diff::Kind::Context;
                    ++diffLineIndex;
                    for (std::size_t k = 0; k < pieces.size(); ++k) {
                        codeLines.push_back(pieces[k]);
                        codeStarts.push_back(k == 0 ? 1 : 0);
                        diffTints.push_back(tint);
                    }
                    if (n2 == std::string::npos) { p = shown.size() + 1; break; }
                    p = n2 + 1;
                }
                const std::string cardTitle =
                    diffParse ? diffParse->title() + "  \xc2\xb7  " +
                                    hanabi::unified_diff::counts(diffParse->additions,
                                                                 diffParse->deletions)
                              : std::string();
                const float reasonH =
                    chartReason.empty() ? 0.0f : chart_reason_h(chartReason, textW);
                const float blockH = reasonH + code_block_h(
                    static_cast<int>(codeLines.size()), diffParse.has_value() || !lang.empty());
                const float segTop = y;
                const float segBot = y + blockH;
                y = segBot;
                const bool visible =
                    !cull || (segBot >= winTop && segTop <= winBot);
                if (!visible) {
                    pending += blockH;
                } else {
                    flush(9000 + seg);
                    if (!chartReason.empty())
                        render_chart_reason(ctx, parent, 30000 + seg, chartReason, textW);
                    if (diffParse)
                        render_code_block(ctx, parent, 100 + seg, cardTitle, codeLines,
                                          textW, &codeStarts, &diffTints);
                    else
                        render_code_block(ctx, parent, 100 + seg, lang, codeLines,
                                          textW, &codeStarts);
                }
                ++seg;
                start = p;
                continue;
            }

            // ---- Markdown image: ONE atomic segment --------------------------
            if (const auto im = hanabi::md_image::parse_line(line)) {
                const float blockH = md_image_h(*im, textW);
                const float segTop = y;
                const float segBot = y + blockH;
                y = segBot;
                const bool visible = !cull || (segBot >= winTop && segTop <= winBot);
                if (!visible) {
                    pending += blockH;
                } else {
                    flush(9000 + seg);
                    render_md_image(ctx, parent, 100 + seg, *im, textW, blockH);
                }
                ++seg;
                if (nl == std::string::npos) break;
                start = nl + 1;
                continue;
            }
            // ---- Heading: ONE atomic segment (leading gap + text row) ------
            if (const int level = md_heading_level(line); level > 0) {
                const float blockH = heading_seg_h_for(line, textW);
                const float segTop = y;
                const float segBot = y + blockH;
                y = segBot;
                const bool visible =
                    !cull || (segBot >= winTop && segTop <= winBot);
                if (!visible) {
                    pending += blockH;
                } else {
                    flush(9000 + seg);
                    render_heading(ctx, parent, seg, level,
                                   md_heading_text(line), blockH, findQuery,
                                   messageIndex, findLine);
                }
                ++seg;
                ++findLine;
                if (nl == std::string::npos) break;
                start = nl + 1;
                continue;
            }

            float segH;
            bool blank = line.empty();
            int segLines = 1;
            // Parse inline markdown -> colored spans once; the VISIBLE text
            // drives wrap/height (identical to the measure path), the spans
            // drive the styled draw below.
            InlineParse ip = md_to_spans(line);
            const std::size_t thisFindLine = findLine;
            if (!line.empty()) ++findLine;
            if (blank) {
                segH = kBlankPitch;
            } else {
                // Mirrors rich_body_h's measure exactly -- same function,
                // same width, so the spacers cannot drift from the render.
                segLines = count_lines(ip.visible, textW);
                segH = prose_h(segLines);
                prevProse = true;
                // The room above a line that continues a paragraph rides
                // the spacer mechanism: it is flushed as its own gap right
                // before the line, or folds into an off-window spacer.
                const float above = prose_gap_before(afterProse, line);
                y += above;
                pending += above;
            }
            const float segTop = y;
            const float segBot = y + segH;
            y = segBot;
            const bool visible =
                !cull || (segBot >= winTop && segTop <= winBot);
            if (!visible) {
                pending += segH;      // collapse off-window segment into spacer
            } else if (blank) {
                flush(9000 + seg);
                div(ctx, mk(parent, 100 + seg),
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(segH)})
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_debug_name("asst_gap"));
            } else {
                flush(9000 + seg);
                // Work-tracker ids in this line, coloured before the spans are
                // handed over. Detection reads the VISIBLE text, the same
                // string the measure pass wrapped, so a link can never change
                // where a line breaks.
                std::vector<hanabi::links::Link> lnks = links_in(ip.visible);
                // A thread reference drawn by its title (titled_refs) is a
                // link wherever its name sits in this line.
                for (const auto& [label, id] : richTitleLabels_)
                    for (std::size_t at = ip.visible.find(label); at != std::string::npos;
                         at = ip.visible.find(label, at + label.size()))
                        lnks.push_back(hanabi::links::Link{
                            at, label.size(), std::string(hanabi::links::kThreadPrefix) + id});
                if (!richTitleLabels_.empty())
                    std::sort(lnks.begin(), lnks.end(),
                              [](const auto& a, const auto& b) { return a.off < b.off; });
                colour_links(ip, lnks);
                // Line spacing over 100% on a paragraph that wraps: the
                // extra room goes BETWEEN its lines, which a label cannot
                // say (afterhours_gaps.md #606), so the paragraph becomes a
                // host -- selection, find, links -- over one label per line.
                const bool spacedSeg = spaced_block(segLines);
                const std::string face = side_face(false);
                auto cfg = spacedSeg
                        ? spaced_host_cfg(segH, "asst_line")
                        : ComponentConfig{}
                        .with_label(ip.visible)
                        .with_styled_label(ip.spans)
                        .with_size(ComponentSize{percent(1.0f), pixels(segH)})
                        .with_line_height(pixels(line_pitch()))
                    .with_text_inset(prose_inset_x(), 0.0f)
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_primary())
                        .with_font_size(theme::type::BODY)
                        .with_text_overflow(TextOverflow::Wrap)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_debug_name("asst_line");
                if (!spacedSeg && !face.empty())
                    cfg = cfg.with_font(face, theme::type::BODY);
                // Both bands go BEHIND the glyphs: on_draw_bg runs before the
                // widget's own fill, and this element's fill is transparent.
                // The element's id is not known until it exists, so the draw
                // captures it by reference through a small holder.
                // mk() hands back the entity BEFORE the widget is built, and
                // that entity is the same one every frame, so the draw state
                // lives on it and the callbacks capture one pointer to it
                // (ecs::LineDrawState). They used to capture the text, the
                // query and a shared_ptr for the id -- three heap objects,
                // cloned again by each of afterhours' three ComponentConfig
                // copies. Assigning into the component's existing strings
                // reuses their capacity, so a steady frame allocates none.
                const auto ep = mk(parent, (spacedSeg ? 40000 : 100) + seg);
                Entity& lineEnt = ep.first.get();
                hanabi::control::mark_text_surface(lineEnt);
                auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
                ld.text = ip.visible;
                ld.query = findQuery;
                if (const auto* hits =
                        paint_offsets_for(messageIndex, thisFindLine))
                    ld.findOffsets = *hits;
                else
                    ld.findOffsets.clear();
                ld.links = lnks;
                ld.id = lineEnt.id;
                ld.lead = spacedSeg ? spaced_leading(0.0f)
                                    : hanabi::find_highlight::Leading{};
                ecs::LineDrawState* ldp = &ld;
                cfg = cfg.with_on_draw_bg([ldp](RectangleType r) {
                    hanabi::text_select::draw(ldp->id, r, ldp->text,
                                              theme::type::BODY, ldp->lead);
                    if (!ldp->query.empty())
                        hanabi::find_highlight::draw(r, ldp->text, ldp->query,
                                                     theme::type::BODY,
                                                     &ldp->findOffsets,
                                                     ldp->lead);
                });
                // The underline goes OVER the glyphs' own row, so it is drawn
                // in the foreground pass; the colour alone would leave an id
                // looking like emphasis rather than a link.
                if (!lnks.empty())
                    cfg = cfg.with_on_draw_fg([ldp](RectangleType r) {
                        hanabi::links::draw_underlines(r, ldp->text,
                                                       ldp->links,
                                                       theme::type::BODY,
                                                       ldp->lead);
                    });
                auto lineEl = div(ctx, ep, cfg);
                if (spacedSeg)
                    render_spaced_lines(ctx, lineEl.ent(), ip.visible,
                                        &ip.spans, textW,
                                        theme::text_primary(), face, 0.0f);
                selectable_text(ctx, lineEl.ent(), ip.visible,
                                theme::type::BODY, ld.lead);
                link_hotspot(ctx, lineEl.ent(), ip.visible, lnks,
                             theme::type::BODY, ld.lead);
            }
            ++seg;
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        flush(8888);
        // Guarded, because the ARGUMENTS are what cost: rich_body_h(shown,
        // textW) is a full second measure pass over the whole body -- an
        // md_to_spans and a wrap per line -- and C++ evaluates it whether or
        // not the probe is on. `compare` returning early was doing nothing
        // for the price of the work it was handed.
        if (hanabi::mprobe::on())
            hanabi::mprobe::compare("richbody", rich_body_h(shown, textW),
                                    y - probeStartY);
    }

    // ---- Per-message actions (hover) --------------------------------------
    // afterhours has no text selection on read-only labels (see
    // afterhours_gaps.md #36), so there is no way to drag across an answer and
    // copy it. A per-message Copy is the affordance that replaces it, painted
    // only while the pointer is over that turn and confirmed in place for a
    // moment after a click.
    //
    // It is an OVERLAY on the bubble's top-right corner, which is what Puffin
    // does (`.overlay(alignment: .topTrailing) { copyButton }`, and the button
    // carries the bubble's own fill so it masks the text it covers). It used
    // to be a reserved row UNDER every turn, and the air that row held was
    // never free: 22px plus a 2px gap on every message put 43px between two
    // turns where Puffin puts 24, so the whole transcript ran progressively
    // further down the pane than the reference with every exchange. On
    // `ref/01_home.png` that cost nothing measurable — the reference had no
    // transcript to disagree with — and on `ref/02_thread.png`, which does,
    // removing it is worth 0.62 structural points on `main`, the largest
    // single item in the region.
    //
    // Absolute, so it is skipped everywhere its size would feed into its
    // parent's and the bubble does not grow around it. Its width has to be
    // handed in as a PIXEL value: afterhours refuses percent() on an absolute
    // widget outright (`VALIDATE(false, "Absolute widgets should not use
    // Percent"`), so "as wide as the thing I am overlaying" is not sayable —
    // see afterhours_gaps.md #97.
    static constexpr float kMsgActionsH = 22.0f;

    static model::PaneState* message_action_state() {
        AppComponent* app = app_singleton();
        Pane* pane = painting_pane();
        if (app == nullptr || pane == nullptr || !pane->openSession) return nullptr;
        return &model::pane_states().touch(model::pane_key(
            pane_index(*app, *pane), pane->openSession->summary.id));
    }
    static bool recent_action(const std::string& key,
                              const std::string& recordedKey,
                              std::chrono::steady_clock::time_point at) {
        if (recordedKey != key) return false;
        return std::chrono::steady_clock::now() - at <
               std::chrono::milliseconds(1600);
    }
    static bool recently_copied(const std::string& key) {
        const model::PaneState* state = message_action_state();
        return state != nullptr &&
               recent_action(key, state->copiedMessageKey,
                             state->copiedMessageAt);
    }
    static bool recently_retried(const std::string& key) {
        const model::PaneState* state = message_action_state();
        return state != nullptr &&
               recent_action(key, state->retriedMessageKey,
                             state->retriedMessageAt);
    }
    static void record_copied(const std::string& key) {
        model::PaneState* state = message_action_state();
        if (state == nullptr) return;
        state->copiedMessageKey = key;
        state->copiedMessageAt = std::chrono::steady_clock::now();
    }
    static void record_retried(const std::string& key) {
        model::PaneState* state = message_action_state();
        if (state == nullptr) return;
        state->retriedMessageKey = key;
        state->retriedMessageAt = std::chrono::steady_clock::now();
    }
    enum class ActionIcon { Copy, Quote, Retry };

    static std::string_view icon_debug_stem(ActionIcon icon) {
        switch (icon) {
            case ActionIcon::Retry: return "msg_retry";
            case ActionIcon::Quote: return "msg_quote";
            case ActionIcon::Copy: return "msg_copy";
        }
        return "msg_copy";
    }

    static void draw_copy_action(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_rectangle_outline({cx - 4.0f, cy - 4.0f, 7.0f, 8.0f}, c);
        afterhours::draw_rectangle_outline({cx - 2.0f, cy - 2.0f, 7.0f, 8.0f}, c);
    }
    static void draw_retry_action(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx, cy, 3.2f, 4.4f, 18, c);
        afterhours::draw_line_ex({cx + 2.0f, cy - 4.0f},
                                 {cx + 5.0f, cy - 4.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx + 5.0f, cy - 4.0f},
                                 {cx + 4.0f, cy - 1.0f}, 1.4f, c);
    }
    static void draw_quote_action(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex({cx - 4.0f, cy - 1.0f},
                                 {cx + 2.0f, cy - 1.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx + 2.0f, cy - 1.0f},
                                 {cx + 2.0f, cy + 4.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx - 4.0f, cy - 1.0f},
                                 {cx - 1.0f, cy - 4.0f}, 1.4f, c);
        afterhours::draw_line_ex({cx - 4.0f, cy - 1.0f},
                                 {cx - 1.0f, cy + 2.0f}, 1.4f, c);
    }

    void message_actions(UIContext<InputAction>& ctx, Entity& host,
                         Entity& turn, float hostW, theme::Color hostFill,
                         int index, const std::string& key,
                         const std::string& rawText, int64_t sentAt = 0,
                         bool retryable = false,
                         const std::string& localId = {},
                         const std::vector<api::Attachment>& attachments = {}) {
        model::PaneState* state = message_action_state();
        AppComponent* app = app_singleton();
        Pane* pane = painting_pane();
        const int paneIndex =
            app != nullptr && pane != nullptr ? pane_index(*app, *pane) : 0;
        const std::string paneSuffix = paneIndex == 0 ? "" : "_2";
        const bool copied = recently_copied(key);
        const bool retried = recently_retried(key);
        const bool hovering = ctx.mouse_was_in_subtree(turn.id) ||
                              hanabi::test_hooks::force_hover("msg:" + key);
        const bool focused =
            state != nullptr && state->focusedMessageActionKey == key;
        if (!copied && !retried && !hovering && !focused) return;

        auto bar = div(ctx, mk(host, 8),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(hostW), pixels(kMsgActionsH)})
                .with_absolute_position(0.0f, 0.0f)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("msg_actions" + paneSuffix));

        const std::string stamp =
            show_times() ? fmtutil::clock_time(sentAt) : std::string();
        if (!stamp.empty()) {
            div(ctx, mk(bar.ent(), 2),
                ComponentConfig{}
                    .with_label(stamp)
                    .with_size(ComponentSize{children(), pixels(16)})
                    .with_margin(Margin{.right = pixels(6)})
                    .with_padding(Padding{.right = pixels(4),
                                          .left = pixels(4)})
                    .with_custom_background(hostFill)
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.35f)
                    .with_debug_name("msg_time"));
        }

        const auto add_button = [&](int id, const std::string& debugName,
                                    const std::string& label, bool active,
                                    ActionIcon icon) -> Entity& {
            const float buttonW = icon == ActionIcon::Copy ? 52.0f : 56.0f;
            auto button = div(ctx, mk(bar.ent(), id),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(buttonW),
                                             pixels(18)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{.right = pixels(4), .left = pixels(3)})
                    .with_margin(Margin{.right = pixels(2)})
                    .with_custom_background(hostFill)
                    .with_custom_hover_bg(theme::hover_over(hostFill))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_roundness(0.35f)
                    .with_debug_name(debugName));
            const theme::Color color =
                active ? theme::status_active() : theme::text_faint();
            div(ctx, mk(button.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(11), pixels(16)})
                    .with_transparent_bg()
                    .with_margin(Margin{.right = pixels(2)})
                    .with_on_draw_fg([icon, color](RectangleType r) {
                        switch (icon) {
                            case ActionIcon::Retry:
                                draw_retry_action(r, color);
                                break;
                            case ActionIcon::Quote:
                                draw_quote_action(r, color);
                                break;
                            case ActionIcon::Copy:
                                draw_copy_action(r, color);
                                break;
                        }
                    })
                    .with_debug_name(std::string(icon_debug_stem(icon)) +
                                     "_icon" + paneSuffix));
            div(ctx, mk(button.ent(), 2),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{children(), pixels(16)})
                    .with_transparent_bg()
                    .with_custom_text_color(color)
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(std::string(icon_debug_stem(icon)) +
                                     "_label" + paneSuffix));
            button.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            return button.ent();
        };

        Entity& copyButton =
            add_button(10, "msg_copy_btn" + paneSuffix,
                       copied ? "Copied" : "Copy",
                       copied, ActionIcon::Copy);
        if (copyButton.get<afterhours::ui::HasClickListener>().down) {
            hanabi::clipboard::set_text(rawText);
            hanabi::test_hooks::record_clipboard_text(rawText);
            record_copied(key);
        }

        Entity* quoteButton = nullptr;
        std::vector<std::string> handles;
        for (const api::Attachment& a : attachments)
            handles.push_back(a.name.empty() ? a.media_type : a.name);
        if (hanabi::reply_quote::is_offered(rawText, !handles.empty()) &&
            app != nullptr && pane != nullptr && pane->openSession) {
            Entity& button = add_button(15, "msg_quote_btn" + paneSuffix,
                                        "Quote", false, ActionIcon::Quote);
            quoteButton = &button;
            if (button.get<afterhours::ui::HasClickListener>().down) {
                if (const auto seed =
                        hanabi::reply_quote::seed(rawText, handles)) {
                    const std::string& draftKey =
                        pane->openSession->summary.id;
                    model::PaneState& composerState =
                        model::pane_states().touch(
                            model::pane_key(paneIndex, draftKey));
                    composerState.replyDraft =
                        *seed + composerState.replyDraft;
                    api::disk_cache::save_draft(
                        model::persisted_reply_key(paneIndex, draftKey),
                        composerState.replyDraft);
                    composerState.persistedReplyDraft =
                        composerState.replyDraft;
                    app->focusedPane = paneIndex;
                    app->request_composer_focus();
                }
            }
        }

        Entity* retryButton = nullptr;
        if (retryable) {
            Entity& button = add_button(20, "msg_retry_btn" + paneSuffix,
                                        retried ? "Queued" : "Retry",
                                        retried, ActionIcon::Retry);
            retryButton = &button;
            if (button.get<afterhours::ui::HasClickListener>().down) {
                if (app != nullptr && pane != nullptr && pane->openSession) {
                    app->requestRetrySessionId = pane->openSession->summary.id;
                    api::OutgoingMessage retry;
                    retry.local_id = localId.empty()
                                         ? api::attachments::make_local_id()
                                         : localId;
                    retry.text = rawText;
                    retry.attachments = attachments;
                    retry.target = api::OutgoingTarget{
                        paneIndex, pane->openSession->summary.id,
                        pane->openSession->summary.id};
                    if (!retry.attachments.empty()) retry.auto_retry = false;
                    app->requestRetryMessage = std::move(retry);
                    record_retried(key);
                }
            }
        }

        if (state != nullptr) {
            const bool actionFocused = ctx.has_focus(copyButton.id) ||
                (quoteButton != nullptr && ctx.has_focus(quoteButton->id)) ||
                (retryButton != nullptr && ctx.has_focus(retryButton->id));
            if (actionFocused) state->focusedMessageActionKey = key;
            else if (!hovering && state->focusedMessageActionKey == key)
                state->focusedMessageActionKey.clear();
        }
        (void)index;
    }

    // A conversational message (User / Assistant). Assistant = full-column
    // doc-feed turn (no bubble); User = compact right-aligned MUTED-GREY bubble.
    // Heights match bubble_height() exactly so virtualization spacers line up.
    static void offer_message_menu(UIContext<InputAction>& ctx, Entity& rowEnt,
                                   const api::Message& m) {
        if (!ctx.is_right_click(rowEnt.id)) return;
        AppComponent* app = app_singleton();
        Pane* pane = building_pane();
        if (app == nullptr || pane == nullptr || !pane->openSession || m.id.empty()) return;
        app->open_message_menu(pane->openSession->summary.id, m.id, ctx.mouse.pos.x,
                               ctx.mouse.pos.y);
    }

    void render_message_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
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
        const bool turnStarred = Settings::get().is_turn_starred(app.messageMenuSessionId, turnId);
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
                Settings::get().set_turn_starred(app.messageMenuSessionId, turnId,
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

    void render_bubble(UIContext<InputAction>& ctx, Entity& parent, int index,
                       const api::Message& m, float paneWidth,
                       bool isLive = false,
                       AppComponent::StreamPhase streamPhase =
                           AppComponent::StreamPhase::Idle,
                       float winTop = 0.0f, float winBot = -1.0f,
                       float itemTopY = 0.0f, bool showAuthor = true) {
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
            // Local-first sync suffix (WhatsApp-style), appended to the body on
            // its own trailing line — a nested 2nd child of the user bubble does
            // NOT render in this afterhours build (verified), and the body-text
            // path is the reliable one. LocalOnly ✓ / Persisting ⋯ / Synced ✓✓ /
            // Failed ⚠. Server-loaded messages (sync==None) get no suffix.
            // Local-first sync suffix (font-safe, inline): a nested 2nd child
            // of the user bubble does NOT render in this afterhours build
            // (verified) and '\n' in a label renders as a space, so we append a
            // short faint status word to the body. This is the local-vs-synced
            // signal Gabe asked for (WhatsApp-style, adapted to what renders):
            //   LocalOnly  "· saved locally"  — on this device only
            //   Persisting "· sending…"       — in flight to the server
            //   Synced     "· sent"           — confirmed on the server
            //   Failed     "· not sent"       — held locally, will retry
            std::string userBody = mr.body;
            bool hasSync = (m.sync != api::SyncState::None);
            // The sync state is shown as a real ✓/✓✓ glyph in the bubble's
            // corner (a nested on_draw_fg child, now that gap #28 is fixed) —
            // NOT appended to the body text. See the sync_check child below.
            auto uturn = div(ctx, mk(parent, 200 + index * 10),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), children()})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_margin(Margin{.top = pixels(kTurnGapTop + 10.0f),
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
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kAvatarD),
                                             pixels(kAvatarD)})
                    .with_margin(Margin{.top = pixels(kAvatarTop),
                                        .right = pixels(kAvatarGap)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([](RectangleType rc) {
                        draw_user_avatar(rc);
                    })
                    .with_debug_name("user_avatar"));
            auto bub = div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(bubbleW), children()})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_custom_background(theme::bubble_user_bg())
                    .with_padding(Padding{.top = pixels(kBubblePadTop),
                                          .right = pixels(kBubbleCfgPadX),
                                          .bottom = pixels(kBubblePadBot),
                                          .left = pixels(kBubbleCfgPadX)})
                    .with_corner_radius(kBubbleCorner)
                    .with_debug_name("user_bubble"));
            const std::string uq = paint_query_for(index);
            // Thread references in what the reader wrote (an @ mention) are
            // drawn by their current titles and read as links that open their
            // thread; the drawn names are in the measurement key, so a rename
            // re-measures.
            std::vector<hanabi::links::Link> ulinks = links_in(userBody);
            add_title_links(userBody, titled_refs_of(m), ulinks);
            // Line spacing over 100% on a message of more than one line:
            // one label per line with the room between them (see the
            // assistant path in render_rich_body).
            const bool spacedUser =
                spaced_block(count_lines(userBody, box.textW));
            const std::string uface = side_face(true);
            auto ucfg = spacedUser
                    ? spaced_host_cfg(bodyH, "user_text")
                    : ComponentConfig{}
                    .with_label(userBody)
                    .with_size(ComponentSize{percent(1.0f), pixels(bodyH)})
                    .with_line_height(pixels(line_pitch()))
                    .with_text_inset(prose_inset_x(), 0.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::BODY)
                    .with_text_overflow(TextOverflow::Wrap)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("user_text");
            if (!spacedUser && !uface.empty())
                ucfg = ucfg.with_font(uface, theme::type::BODY);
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
            ucfg = ucfg.with_on_draw_bg([uldp](RectangleType r) {
                hanabi::text_select::draw(uldp->id, r, uldp->text,
                                          theme::type::BODY, uldp->lead);
                if (!uldp->query.empty())
                    hanabi::find_highlight::draw(
                        r, uldp->text, uldp->query, theme::type::BODY,
                        &uldp->findOffsets, uldp->lead);
            });
            InlineParse uip;
            if (!ulinks.empty()) {
                uip.visible = userBody;
                uip.spans.push_back(afterhours::ui::TextSpan{userBody, theme::text_primary()});
                colour_links(uip, ulinks);
                if (!spacedUser) ucfg = ucfg.with_styled_label(uip.spans);
                uld.links = ulinks;
                ucfg = ucfg.with_on_draw_fg([uldp](RectangleType r) {
                    hanabi::links::draw_underlines(r, uldp->text, uldp->links,
                                                   theme::type::BODY,
                                                   uldp->lead);
                });
            } else if (!uld.links.empty()) {
                uld.links.clear();
            }
            auto uEl = div(ctx, uep, ucfg);
            if (spacedUser)
                render_spaced_lines(ctx, uEl.ent(), userBody,
                                    uip.spans.empty() ? nullptr : &uip.spans,
                                    box.textW, theme::text_primary(), uface,
                                    kBodyPad);
            selectable_text(ctx, uEl.ent(), userBody, theme::type::BODY,
                            uld.lead);
            link_hotspot(ctx, uEl.ent(), userBody, ulinks, theme::type::BODY,
                         uld.lead);
            for (std::size_t attachmentIndex = 0;
                 attachmentIndex < m.attachments.size(); ++attachmentIndex) {
                const auto& attachment = m.attachments[attachmentIndex];
                const std::string label =
                    std::string(attachment.is_image() ? "Image · " : "File · ") +
                    attachment.name;
                div(ctx, mk(bub.ent(), 40 + static_cast<int>(attachmentIndex)),
                    ComponentConfig{}
                        .with_label(label)
                        .with_size(ComponentSize{percent(1.0f), pixels(22)})
                        .with_margin(Margin{.top =
                                                pixels(attachmentIndex == 0 ? 6 : 0)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_roundness(0.0f)
                        .with_debug_name("message_attachment_" +
                                         std::to_string(attachmentIndex)));
            }
            // WhatsApp-style sync glyph in the bubble's bottom-right corner.
            // gap #28 (nested child of a custom-bg bubble + on_draw_fg didn't
            // fire) is now FIXED upstream (afterhours bump), so we render the
            // real ✓/✓✓ glyph via draw_sync_check instead of the text suffix.
            if (hasSync) {
                const api::SyncState st = m.sync;
                div(ctx, mk(bub.ent(), 3),
                    ComponentConfig{}
                        .with_label(" ")
                        .with_size(ComponentSize{percent(1.0f), pixels(12)})
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_on_draw_fg([st](RectangleType r) {
                            draw_sync_check(st, r.x + r.width - 4.0f,
                                            r.y + r.height * 0.5f);
                        })
                        .with_debug_name("sync_check"));
            }
            (void)hasSync;
            // Link-preview cards under the reader's own message (kt-nede):
            // inside the bubble, under the text, at the bubble's inner width.
            if (AppComponent* app = app_singleton(); app && !isLive)
                render_link_strip(ctx, bub.ent(), *app, m,
                                  m.id.empty() ? ("msg" + std::to_string(index))
                                               : m.id,
                                  bubbleW - 2.0f * kBubbleCfgPadX);
            message_actions(ctx, bub.ent(), uturn.ent(), bubbleW,
                            theme::bubble_user_bg(), index,
                            m.id.empty() ? ("msg" + std::to_string(index))
                                         : m.id,
                            m.text, m.created_at,
                            m.sync != api::SyncState::Persisting &&
                                std::all_of(
                                    m.attachments.begin(), m.attachments.end(),
                                    [](const api::Attachment& attachment) {
                                        return !attachment.path.empty();
                                    }),
                            m.local_id, m.attachments);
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
        const std::string shown =
            folded ? first_n_lines(mr.body, textW, kFoldLines) : mr.body;

        auto turn = div(ctx, mk(parent, 200 + index * 10),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(kTurnGapTop + 8.0f),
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

        // Meta row above the body: STATE only, right-aligned, on the first
        // assistant message of a turn (V2 grouping) — continuation fragments
        // suppress it. It used to lead with a relative time; Puffin stamps no
        // turn, so the time is gone and the row exists only when the run has a
        // subtitle or is still arriving. When it has nothing to say it is not
        // emitted at all, and has_author_row is what both the measure and this
        // draw ask so the 18px cannot drift.
        const bool starred = turn_starred_at(index);
        const bool authorRow = has_author_row(m, isLive, showAuthor) || (showAuthor && starred);
        if (authorRow) {
        const std::string ts = turn_meta_text(m, isLive);
        auto arow = div(ctx, mk(turn.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kAuthorH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_margin(Margin{.bottom = pixels(kAuthorGap)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("asst_arow"));
        if (starred)
            div(ctx, mk(arow.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kAuthorH), pixels(kAuthorH)})
                    .with_transparent_bg()
                    .with_margin(Margin{.right = pixels(4)})
                    .with_on_draw_fg([](RectangleType r) {
                        hanabi::icons::draw_at("star", r.x + r.width * 0.5f,
                                               r.y + r.height * 0.5f, 11.0f,
                                               theme::accent());
                    })
                    .with_debug_name("asst_star"));
        div(ctx, mk(arow.ent(), 2),
            ComponentConfig{}
                .with_label(ts)
                .with_size(ComponentSize{children(), pixels(kAuthorH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Right)
                .with_roundness(0.0f)
                .with_debug_name("asst_ts"));
        }  // authorRow
        // Body starts below the turn's top margin + meta row (when shown):
        // cull the body's off-screen line-segments (intra-message
        // virtualization). Must mirror bubble_height's author-row term exactly.
        const float bodyStartY =
            itemTopY + (kTurnGapTop + 8.0f) +
            (authorRow ? (kAuthorH + kAuthorGap) : 0.0f) + kBubblePadTop;
        // The body lives inside a left-aligned bubble now (the reference draws
        // the assistant's answer on its own dark surface, not as bare column
        // text). Its padding is the same two constants bubble_height adds.
        auto asstBubble = div(ctx, mk(turn.ent(), 5),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(asst_bubble_w(paneWidth)),
                                         children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::bubble_assistant_bg())
                .with_padding(Padding{.top = pixels(kBubblePadTop),
                                      .right = pixels(kBubbleCfgPadX),
                                      .bottom = pixels(kBubblePadBot),
                                      .left = pixels(kBubbleCfgPadX)})
                .with_corner_radius(kBubbleCorner)
                .with_debug_name("asst_bubble"));
        // THINKING INDICATOR (Gabe: "we are missing these 'in progress, I'm
        // thinking' UI"): while the live turn is still THINKING (no visible
        // tokens yet), show a pulsing accent dot + an italic "Thinking…" label
        // + an elapsed timer, instead of the plain "thinking…" body text. Once
        // real tokens stream in (phase Streaming), fall through to the normal
        // document render so the text takes over.
        if (isLive && streamPhase == AppComponent::StreamPhase::Thinking) {
            render_thinking_indicator(ctx, asstBubble.ent(), app);
        } else {
            // The drawn thread names in this reply, for its lines' links.
            richTitleLabels_ = titled_refs_of(m).labels;
            liveBody_ = isLive;
            render_rich_body(ctx, asstBubble.ent(), shown, textW, winTop,
                             winBot, bodyStartY, paint_query_for(index), index);
            liveBody_ = false;
            richTitleLabels_.clear();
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
            div(ctx, mk(turn.ent(), 7),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(textW), pixels(imgH)})
                    .with_margin(Margin{.top = pixels(8), .bottom = pixels(4)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([ip, textW, imgH](RectangleType r) {
                        hanabi::inline_image::draw(ip, r.x, r.y, textW, imgH);
                    })
                    .with_debug_name("asst_image"));
        }

        if (app && !isLive &&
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
                    .with_font_size(theme::type::SM)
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
        if (app && !isLive) render_link_strip(ctx, turn.ent(), *app, m, mkey, textW);
        message_actions(ctx, asstBubble.ent(), turn.ent(),
                        asst_bubble_w(paneWidth), theme::bubble_assistant_bg(),
                        index, mkey, m.text, m.created_at);
    }

    // A System message: a quiet, centered, muted caption — conversation
    // metadata (a session boundary / mode note), NOT a dialogue bubble.
    void render_meta_line(UIContext<InputAction>& ctx, Entity& parent,
                          int index, const api::Message& m, float paneWidth) {
        std::string txt = m.text;
        std::string age =
            show_times() ? fmtutil::relative_time(m.created_at) : std::string();
        if (!age.empty() && !txt.empty()) txt += "   \xc2\xb7   " + age;
        const float budget = paneWidth - kMetaLineCloseGutter;
        div(ctx, mk(parent, 200 + index * 10),
            ComponentConfig{}
                .with_label(hanabi::text::fit_to_width(
                    txt, budget,
                    [](const char* s) {
                        return theme::text_px(s, theme::type::SM);
                    }))
                .with_size(ComponentSize{percent(1.0f), pixels(22)})
                .with_margin(Margin{.top = pixels(8), .right = pixels(0),
                                    .bottom = pixels(8), .left = pixels(0)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("meta_line"));
    }
    // ---- Tool-row metadata derivation ------------------------------------
    // api::Message now carries the real tool fields the backend supplies
    // (tool_node / tool_status / tool_duration_ms / tool_result), so the
    // renderer reads those directly — no fabricated per-message values. Counts
    // come from the real pile size (one Tool message == one call).
    static std::string format_tool_duration(int64_t durationMs) {
        if (durationMs <= 0) return "";
        long long s = durationMs / 1000;
        if (s < 1) return std::to_string(durationMs) + "ms";
        if (s < 60) return std::to_string(s) + "s";
        long long mn = s / 60;
        long long rs = s % 60;
        return rs ? (std::to_string(mn) + "m" + std::to_string(rs) + "s")
                  : (std::to_string(mn) + "m");
    }
    static std::string tool_duration(const api::Message& m) {
        return format_tool_duration(m.tool_duration_ms);
    }
    static std::string tool_node(const api::Message& m) {
        // Prefer the REAL node the backend supplied (tool input -> tool_node).
        if (!m.tool_node.empty()) return m.tool_node;
        // Back-compat: some paths embed it as a "[node] cmd" text prefix.
        if (m.text.size() > 2 && m.text.front() == '[') {
            size_t close = m.text.find(']');
            if (close != std::string::npos && close > 1)
                return m.text.substr(1, close - 1);
        }
        return "";  // unknown node -> show nothing (no fabricated cli:NNNNNN)
    }
    static std::string tool_command(const api::Message& m) {
        std::string t = redact_secrets(m.text);
        size_t nl = t.find('\n');
        if (nl != std::string::npos) t = t.substr(0, nl);
        const std::string node = tool_node(m);
        const std::string prefix = node.empty() ? "" : ("[" + node + "] ");
        if (!prefix.empty() && t.starts_with(prefix)) t.erase(0, prefix.size());
        if (t.empty()) t = !m.subtitle.empty() ? m.subtitle : std::string("tool call");
        return t;
    }
    static std::string tool_label(const api::Message& m) {
        if (const std::string line = narration_text(m); !line.empty()) return line;
        const std::string command = tool_command(m);
        std::string out;
        const std::string name = api::tool_kinds::display_name(m.subtitle);
        if (!name.empty() && name != command) out = name;
        const std::string node = tool_node(m);
        if (!node.empty()) {
            if (!out.empty()) out += "  \xc2\xb7  ";
            out += "[" + node + "]";
        }
        if (!command.empty() && command != out) {
            if (!out.empty()) out += "  \xc2\xb7  ";
            out += command;
        }
        return out;
    }
    static bool tool_failed(const api::Message& m) {
        return m.tool_status == "failed" || m.tool_status == "error";
    }
    static std::string pile_duration(const std::vector<api::Message>& msgs,
                                     int lo, int hi) {
        int64_t total = 0;
        for (int i = lo; i < hi; ++i)
            if (msgs[i].tool_duration_ms > 0) total += msgs[i].tool_duration_ms;
        return format_tool_duration(total);
    }
    static std::string pile_status(const std::vector<api::Message>& msgs,
                                   int lo, int hi) {
        std::string status;
        for (int i = lo; i < hi; ++i) {
            if (tool_failed(msgs[i])) return "failed";
            if (msgs[i].tool_status == "running") status = "running";
            else if (status.empty() && !msgs[i].tool_status.empty())
                status = msgs[i].tool_status;
        }
        return status;
    }

    static void draw_wrench(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.2f, cy + 3.2f},
                                 afterhours::vec2{cx + 1.6f, cy - 1.6f}, 1.6f,
                                 c);
        afterhours::draw_ring(cx + 2.6f, cy - 2.6f, 1.4f, 2.8f, 16, c);
    }
    static void draw_terminal(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy - 1.5f},
                                 afterhours::vec2{cx - 1.0f, cy}, 1.3f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 1.0f, cy},
                                 afterhours::vec2{cx - 3.0f, cy + 1.5f}, 1.3f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx + 0.5f, cy + 1.8f},
                                 afterhours::vec2{cx + 3.2f, cy + 1.8f}, 1.3f,
                                 c);
    }
    // Each tool kind's own mark, drawn from the same primitives the wrench
    // is, so a reader tells a read from a grep from a shell at a glance.
    static void draw_page(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        for (int i = -1; i <= 1; ++i) {
            const float y = cy + i * 2.6f;
            const float w = (i == 1) ? 2.2f : 3.4f;
            afterhours::draw_line_ex(afterhours::vec2{cx - 3.4f, y},
                                     afterhours::vec2{cx + w, y}, 1.3f, c);
        }
    }
    static void draw_pen(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.2f, cy + 3.2f},
                                 afterhours::vec2{cx + 2.8f, cy - 2.8f}, 1.7f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.4f, cy + 3.6f},
                                 afterhours::vec2{cx - 0.6f, cy + 3.6f}, 1.3f,
                                 c);
    }
    static void draw_pen_over_line(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 2.6f, cy + 1.6f},
                                 afterhours::vec2{cx + 3.0f, cy - 4.0f}, 1.6f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.6f, cy + 4.0f},
                                 afterhours::vec2{cx + 3.6f, cy + 4.0f}, 1.2f,
                                 c);
    }
    static void draw_magnifier(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx - 1.0f, cy - 1.0f, 1.8f, 3.0f, 16, c);
        afterhours::draw_line_ex(afterhours::vec2{cx + 1.2f, cy + 1.2f},
                                 afterhours::vec2{cx + 3.6f, cy + 3.6f}, 1.6f,
                                 c);
    }
    static void draw_asterisk(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx, cy - 3.6f},
                                 afterhours::vec2{cx, cy + 3.6f}, 1.3f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.1f, cy - 1.8f},
                                 afterhours::vec2{cx + 3.1f, cy + 1.8f}, 1.3f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.1f, cy + 1.8f},
                                 afterhours::vec2{cx + 3.1f, cy - 1.8f}, 1.3f,
                                 c);
    }
    static void draw_globe(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx, cy, 2.6f, 3.8f, 20, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.6f, cy},
                                 afterhours::vec2{cx + 3.6f, cy}, 1.1f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx, cy - 3.6f},
                                 afterhours::vec2{cx, cy + 3.6f}, 1.1f, c);
    }
    static void draw_agent_mark(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_ring(cx, cy - 1.4f, 1.2f, 2.4f, 14, c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.2f, cy + 3.4f},
                                 afterhours::vec2{cx + 3.2f, cy + 3.4f}, 1.4f,
                                 c);
    }
    static void draw_tool_kind(api::tool_kinds::Kind kind, RectangleType r,
                               theme::Color c) {
        using api::tool_kinds::Kind;
        switch (kind) {
            case Kind::Read: draw_page(r, c); return;
            case Kind::Write: draw_pen(r, c); return;
            case Kind::Edit: draw_pen_over_line(r, c); return;
            case Kind::Shell: draw_terminal(r, c); return;
            case Kind::Grep: draw_magnifier(r, c); return;
            case Kind::Glob: draw_asterisk(r, c); return;
            case Kind::Web: draw_globe(r, c); return;
            case Kind::SubAgent: draw_agent_mark(r, c); return;
            case Kind::Step: draw_quote(r, c); return;
            case Kind::Generic: break;
        }
        draw_wrench(r, c);
    }
    static void draw_quote(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        for (int i = -1; i <= 1; i += 2) {
            const float x = cx + i * 2.4f;
            afterhours::draw_line_ex(afterhours::vec2{x + 0.8f, cy - 2.6f},
                                     afterhours::vec2{x - 0.8f, cy + 0.6f}, 1.5f, c);
        }
    }
    static std::string narration_text(const api::Message& m) {
        if (api::tool_kinds::classify(m.subtitle) != api::tool_kinds::Kind::Step) return {};
        if (!m.tool_input.empty()) return api::tool_kinds::step_text(m.tool_input);
        std::string t = m.text;
        if (const size_t nl = t.find('\n'); nl != std::string::npos) t.resize(nl);
        if (t.empty() || t == m.subtitle || t.size() > api::tool_kinds::kStepTextCap) return {};
        return t;
    }
    static bool is_narration(const api::Message& m) { return !narration_text(m).empty(); }
    static int narration_rows(const std::vector<api::Message>& msgs, int lo, int hi) {
        int n = 0;
        for (int i = lo; i < hi; ++i)
            if (is_narration(msgs[i])) ++n;
        return n;
    }
    static void draw_check(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy + 0.2f},
                                 afterhours::vec2{cx - 0.8f, cy + 2.6f}, 1.7f,
                                 c);
        afterhours::draw_line_ex(afterhours::vec2{cx - 0.8f, cy + 2.6f},
                                 afterhours::vec2{cx + 3.4f, cy - 2.8f}, 1.7f,
                                 c);
    }

    // A single checkmark centered on a point (cx,cy), tinted `c`.
    static void draw_check_at(float cx, float cy, theme::Color c) {
        afterhours::draw_line_ex({cx - 3.0f, cy + 0.2f}, {cx - 0.8f, cy + 2.6f},
                                 1.5f, c);
        afterhours::draw_line_ex({cx - 0.8f, cy + 2.6f}, {cx + 3.4f, cy - 2.8f},
                                 1.5f, c);
    }

    // Local-first sync badge (WhatsApp-style), drawn RIGHT-anchored at (rx,cy)
    // — rx is the RIGHT edge of the glyph. Gray single check = LocalOnly, gray
    // clock-ish dot = Persisting, accent DOUBLE check = Synced, amber check +
    // dot = Failed.
    static void draw_sync_check(api::SyncState st, float rx, float cy) {
        switch (st) {
            case api::SyncState::LocalOnly:
                // single gray check
                draw_check_at(rx - 4.0f, cy, theme::text_faint());
                break;
            case api::SyncState::Persisting: {
                // small gray filled dot (in-flight to the server)
                afterhours::draw_circle_v({rx - 4.0f, cy}, 2.6f,
                                          theme::text_faint());
                break;
            }
            case api::SyncState::Synced: {
                // double accent check (two overlapping checks)
                const theme::Color a = theme::status_active();
                draw_check_at(rx - 4.0f, cy, a);
                draw_check_at(rx - 8.5f, cy, a);
                break;
            }
            case api::SyncState::Failed: {
                // amber check + a small dot (held, will retry)
                const theme::Color amber = theme::tag_ready_fg();
                (void)amber;
                const theme::Color warn = theme::status_blocked();
                draw_check_at(rx - 4.0f, cy, warn);
                afterhours::draw_circle_v({rx - 11.0f, cy}, 1.4f, warn);
                break;
            }
            default:  // includes SyncState::None
                break;
        }
    }

    // ---- Tool row heights (mirror render exactly for virtualization) ------
    static constexpr float kToolRowH = 28.0f;
    static constexpr float kToolRowGap = 4.0f;
    static constexpr float kSubRowH = 22.0f;

    // ---- Diff colouring (src/util/diff.h decides WHAT a line is) ---------
    //
    // The hues are the theme's existing on-background status pair — the red
    // and green already tuned to read as red and green on BOTH palettes (see
    // the status_blocked / status_review note in theme.h). A diff does not
    // need a second opinion about what red means, and inventing a token per
    // feature is how a palette stops being one.
    static theme::Color diff_line_fg(hanabi::diff::LineKind kind) {
        switch (kind) {
            case hanabi::diff::LineKind::Added: return theme::status_review();
            case hanabi::diff::LineKind::Removed: return theme::status_blocked();
            case hanabi::diff::LineKind::Hunk: return theme::accent();
            case hanabi::diff::LineKind::Meta: return theme::text_faint();
            case hanabi::diff::LineKind::Context: break;
        }
        return theme::text_secondary();
    }
    // The band behind a changed row. Pre-composited over the panel fill
    // because a UI rect cannot alpha-blend (afterhours gap #13): passing a
    // low-alpha token straight in paints a harsh near-opaque block.
    static std::optional<theme::Color> diff_line_bg(
        hanabi::diff::LineKind kind) {
        const auto wash = [](theme::Color c) {
            return theme::over(theme::Color{c.r, c.g, c.b, 28},
                               theme::code_bg());
        };
        switch (kind) {
            case hanabi::diff::LineKind::Added:
                return wash(theme::status_review());
            case hanabi::diff::LineKind::Removed:
                return wash(theme::status_blocked());
            default: break;
        }
        return std::nullopt;
    }
    // The row's debug name says what the line was read as. A test can assert a
    // name; it cannot assert a colour (the harness has no colour property), so
    // the name IS how the classification is checked from outside.
    static std::string diff_line_name(hanabi::diff::LineKind kind, size_t i,
                                      const std::string& prefix = "tool_out") {
        const std::string idx = "_" + std::to_string(i);
        switch (kind) {
            case hanabi::diff::LineKind::Added: return prefix + "_add" + idx;
            case hanabi::diff::LineKind::Removed: return prefix + "_del" + idx;
            case hanabi::diff::LineKind::Hunk: return prefix + "_hunk" + idx;
            case hanabi::diff::LineKind::Meta: return prefix + "_meta" + idx;
            case hanabi::diff::LineKind::Context: break;
        }
        return prefix + "_line" + idx;
    }

    // A single tool block is expandable IF it has captured output (tool_result)
    // to show. Keyed in expandedPiles by the message id (shared with piles).
    static bool tool_block_expandable(const api::Message& m) {
        return !m.tool_result.empty();
    }

    // ---- Tool fold defaults (src/ui/fold_menu.h) --------------------------
    // The mode belongs to the THREAD being rendered, so it is read off the
    // pane that is being painted rather than off the app: two panes on two
    // threads have two answers, and the composer strip's own popover (built
    // outside any pane) means the focused one.
    static hanabi::fold::Mode fold_mode() {
        const Pane* p = painting_pane();
        if (p == nullptr || !p->openSession) return hanabi::fold::kDefault;
        const std::string& id = p->openSession->summary.id;
        const Settings& s = Settings::get();
        // A choice made IN this conversation wins; with none, the Appearance
        // default decides whether the rows start open.
        if (s.has_tool_fold(id)) return hanabi::fold::from_int(s.get_tool_fold(id));
        return s.get_disclosure_chips_open() ? hanabi::fold::Mode::Expand
                                             : hanabi::fold::kDefault;
    }
    // Auto's rule: a short captured result is worth the space, a long one is a
    // log. No result at all means there is nothing to open.
    static bool auto_opens(const api::Message& m) {
        return !m.tool_result.empty() &&
               m.tool_result.size() < hanabi::fold::kAutoResultChars;
    }
    // The result Auto judges a PILE by: the first call in it that captured
    // one. `msgs[lo]` may have run silently while the call after it is the one
    // with output, and folding on that would be judging a row by a result it
    // does not have.
    static const api::Message& pile_result_row(
        const std::vector<api::Message>& msgs, int lo, int hi) {
        for (int k = lo; k < hi; ++k)
            if (!msgs[k].tool_result.empty()) return msgs[k];
        return msgs[lo];
    }
    // The ONE answer to "is this tool row open" — read by the measure pass and
    // by the draw. A second copy of this decision is precisely how a row
    // measures one height and paints another, which desyncs every
    // virtualization spacer below it.
    static bool tool_is_open(AppComponent& app, const std::string& key,
                             const api::Message& resultRow) {
        if (!key.empty() && app.collapsedPiles.count(key) != 0) return false;
        if (!key.empty() && app.expandedPiles.count(key) != 0) return true;
        switch (fold_mode()) {
            case hanabi::fold::Mode::Expand: return true;
            case hanabi::fold::Mode::Auto: return auto_opens(resultRow);
            case hanabi::fold::Mode::Fold: break;
        }
        return false;
    }
    // A click records what the reader wants for THAT row, as an override on
    // the mode — so closing one row under "Expand all" does not silently
    // demote the whole thread back to folded.
    static void tool_toggle(AppComponent& app, const std::string& key,
                            bool wasOpen, int messageIndex) {
        if (key.empty()) return;
        app.expandedPiles.erase(key);
        app.collapsedPiles.erase(key);
        if (wasOpen) app.collapsedPiles.insert(key);
        else app.expandedPiles.insert(key);
        invalidate_item_geometry(messageIndex);
    }

    // Max output lines shown when a single tool block is expanded (keeps a huge
    // dump from dominating the pane; the row stays a peek, not the full log).
    static constexpr int kToolOutLines = 8;

    // The lines the expanded panel shows — the ONE list, built once and read
    // by both the measure (tool_out_height, below) and the draw
    // (render_tool_block). It used to be two walks of the same string that
    // happened to agree: the measure counted newlines and capped the count,
    // the draw cut the string at the Nth newline and split what was left. Two
    // readings of one text is exactly how a panel ends up a row taller than
    // the space reserved for it, and every virtualization spacer below it
    // moves. Now there is nothing to disagree about — the height is this
    // vector's size, and the rows are its elements.
    static std::vector<std::string> tool_out_lines(const api::Message& m,
                                                   int cap) {
        hanabi::prof::Scope _p("text.tool_out_lines");
        std::vector<std::string> out;
        size_t start = 0;
        const std::string& text = m.tool_result;
        if (text.empty()) return out;
        while (start <= text.size() && out.size() < static_cast<size_t>(cap)) {
            const size_t nl = text.find('\n', start);
            std::string line =
                text.substr(start, (nl == std::string::npos ? text.size() : nl) -
                                       start);
            // Tabs -> 2 spaces for stable columns (same as code lines).
            for (size_t t = line.find('\t'); t != std::string::npos;
                 t = line.find('\t', t))
                line.replace(t, 1, "  ");
            out.push_back(std::move(line));
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
        return out;
    }

    // Height of the expanded output panel for a single tool block (0 if not
    // The expanded output panel's own box height (0 if not expanded / no
    // output). It counts the SAME vector render_tool_block draws from, so the
    // two cannot disagree, and it asks tool_is_open so the session's fold mode
    // decides what counts as open rather than a second copy of that rule.
    float tool_out_box_h(AppComponent& app, const api::Message& m) {
        if (!tool_block_expandable(m)) return 0.0f;
        const std::string key = m.id.empty() ? "" : m.id;
        if (!tool_is_open(app, key, m)) return 0.0f;
        return static_cast<float>(tool_out_lines(m, kToolOutLines).size()) *
                   line_pitch() +
               12.0f;  // + panel pad
    }
    // The space that panel takes in the column: its box plus its own bottom
    // margin, which the measure used to leave out (same 4px omission as
    // sub_out_height, found the same way).
    float tool_out_height(AppComponent& app, const api::Message& m) {
        const float box = tool_out_box_h(app, m);
        return box <= 0.0f ? 0.0f : box + kToolRowGap;
    }
    float tool_block_height(AppComponent& app, const api::Message& m) {
        hanabi::prof::Scope _p("measure.tool_block_h");
        return kToolRowGap + kToolRowH + kToolRowGap + tool_out_height(app, m);
    }
    float tool_pile_height(AppComponent& app,
                           const std::vector<api::Message>& msgs, int lo,
                           int hi) {
        hanabi::prof::Scope _p("measure.tool_pile_h");
        const std::string key =
            msgs[lo].id.empty() ? ("pile" + std::to_string(lo)) : msgs[lo].id;
        const bool open = tool_is_open(app, key, pile_result_row(msgs, lo, hi));
        float h = kToolRowGap + kToolRowH + kToolRowGap;
        if (open) {
            h += (hi - lo) * (kSubRowH + 2.0f) + 6.0f;
            // + each sub-row's output-detail panel (0 when no captured result).
            for (int k = lo; k < hi; ++k) h += sub_out_height(msgs[k]);
        }
        return h;
    }

    static void draw_tool_fail(RectangleType r, theme::Color c) {
        const float cx = r.x + r.width * 0.5f;
        const float cy = r.y + r.height * 0.5f;
        afterhours::draw_line_ex(afterhours::vec2{cx - 3.0f, cy - 3.0f},
                                 afterhours::vec2{cx + 3.0f, cy + 3.0f}, 1.7f, c);
        afterhours::draw_line_ex(afterhours::vec2{cx + 3.0f, cy - 3.0f},
                                 afterhours::vec2{cx - 3.0f, cy + 3.0f}, 1.7f, c);
    }

    void tool_count_badge(UIContext<InputAction>& ctx, Entity& parent,
                          int count, float rowW) {
        constexpr float badgeW = 82.0f;
        auto badge = div(ctx, mk(parent, 31),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(badgeW), pixels(18)})
                .with_absolute_position((rowW - badgeW) * 0.5f, 5.0f)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_custom_background(theme::panel_bg())
                .with_roundness(0.5f)
                .with_debug_name("tool_count"));
        div(ctx, mk(badge.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(12), pixels(18)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(2)})
                .with_on_draw_fg([](RectangleType r) {
                    hanabi::icons::draw_at("layers", r.x + r.width * 0.5f,
                                           r.y + r.height * 0.5f, 11.0f,
                                           theme::text_secondary());
                })
                .with_debug_name("tool_count_icon"));
        div(ctx, mk(badge.ent(), 2),
            ComponentConfig{}
                .with_label(std::to_string(count) + " tool calls")
                .with_size(ComponentSize{children(), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("tool_count_n"));
    }

    static float tool_status_width(const std::string& dur,
                                   const std::string& status) {
        float width = 0.0f;
        if (!dur.empty()) width += 42.0f;
        if (!status.empty()) width += std::min(78.0f, 12.0f + 6.0f * status.size());
        if (!status.empty()) width += 14.0f;
        return width;
    }

    void tool_status_cluster(UIContext<InputAction>& ctx, Entity& parent,
                             const std::string& dur,
                             const std::string& status, float rowW) {
        const float clusterW = tool_status_width(dur, status);
        if (clusterW <= 0.0f) return;
        const bool failed = status == "failed" || status == "error";
        auto cluster = div(ctx, mk(parent, 41),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(clusterW), pixels(18)})
                .with_absolute_position(rowW - 16.0f - clusterW, 5.0f)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("tool_status_cluster"));
        if (!dur.empty()) {
            div(ctx, mk(cluster.ent(), 1),
                ComponentConfig{}
                    .with_label(dur)
                    .with_size(ComponentSize{pixels(38), pixels(18)})
                    .with_margin(Margin{.right = pixels(4)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Right)
                    .with_roundness(0.0f)
                    .with_debug_name("tool_dur"));
        }
        if (!status.empty()) {
            const float statusW = std::min(72.0f, 8.0f + 6.0f * status.size());
            div(ctx, mk(cluster.ent(), 2),
                ComponentConfig{}
                    .with_label(fmtutil::ellipsize(status, 12))
                    .with_size(ComponentSize{pixels(statusW), pixels(18)})
                    .with_margin(Margin{.right = pixels(2)})
                    .with_transparent_bg()
                    .with_custom_text_color(failed ? theme::tag_blocked_fg()
                                                   : theme::text_faint())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Right)
                    .with_roundness(0.0f)
                    .with_debug_name("tool_status"));
            const theme::Color dotC = failed ? theme::tag_blocked_fg()
                                             : theme::status_active();
            div(ctx, mk(cluster.ent(), 3),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(12), pixels(18)})
                    .with_transparent_bg()
                    .with_on_draw_fg([dotC, failed](RectangleType r) {
                        if (failed) draw_tool_fail(r, dotC);
                        else afterhours::draw_circle_v(
                            {r.x + r.width * 0.5f, r.y + r.height * 0.5f},
                            3.0f, dotC);
                    })
                    .with_debug_name("tool_check"));
        }
    }

    Entity& tool_row(UIContext<InputAction>& ctx, Entity& parent, int idbase,
                     float rowW, bool expandable, bool open,
                     const std::string& command, int count,
                     const std::string& dur, const std::string& status,
                     bool showCount = true,
                     api::tool_kinds::Kind kind = api::tool_kinds::Kind::Generic) {
        auto head = div(ctx, mk(parent, idbase),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW), pixels(kToolRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(0), .right = pixels(16),
                                      .bottom = pixels(0), .left = pixels(10)})
                .with_margin(Margin{.top = pixels(kToolRowGap),
                                    .bottom = pixels(kToolRowGap)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_cursor(expandable ? afterhours::ui::CursorType::Pointer
                                        : afterhours::ui::CursorType::Default)
                .with_roundness(0.0f)
                .with_debug_name("tool_head"));
        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(12), pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([expandable, open](RectangleType r) {
                    if (expandable)
                        hanabi::glyph::chevron(r, !open, theme::text_faint(),
                                               3.2f);
                })
                .with_debug_name("tool_chev"));
        div(ctx, mk(head.ent(), 2),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(16), pixels(18)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(6)})
                .with_on_draw_fg([kind](RectangleType rr) {
                    draw_tool_kind(kind, rr, theme::text_faint());
                })
                .with_debug_name("tool_icon" +
                                 api::tool_kinds::debug_suffix(kind)));
        const float leadW = 34.0f;
        const float rightW = tool_status_width(dur, status);
        const float commandRight = showCount
            ? (rowW * 0.5f - 45.0f)
            : (rowW - 16.0f - rightW - 8.0f);
        float commandW = commandRight - 10.0f - leadW;
        if (commandW < 44.0f) commandW = 44.0f;
        div(ctx, mk(head.ent(), 3),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(command, 120))
                .with_size(ComponentSize{pixels(commandW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("tool_cmd"));
        if (showCount) tool_count_badge(ctx, head.ent(), count, rowW);
        tool_status_cluster(ctx, head.ent(), dur, status, rowW);
        return head.ent();
    }

    // Collapsed PILE of >=2 consecutive tool messages: one dense header that
    // expands to indented nested per-node sub-rows.
    // ---- Stretches of unattended work (ui/work_stretch.h) -------------------
    static constexpr float kStretchHeadH = kToolRowGap + kToolRowH + kToolRowGap;

    template <class KindAt>
    static hanabi::stretch::Facts stretch_facts(const std::vector<api::Message>& msgs, int lo,
                                                int hi, KindAt&& kind_at) {
        using K = hanabi::stretch::Kind;
        hanabi::stretch::Facts f;
        bool inRun = false;
        std::int64_t oldest = 0, newest = 0;
        for (int k = lo; k < hi; ++k) {
            const api::Message& m = msgs[k];
            const K kind = kind_at(k);
            if (kind == K::Step) {
                if (!inRun) ++f.runs;
                inRun = true;
                if (!is_narration(m)) {
                    ++f.steps;
                    if (tool_failed(m)) ++f.errors;
                    if (m.tool_duration_ms > 0) f.active_ms += m.tool_duration_ms;
                }
                if (m.tool_status == "running") f.streaming = true;
            } else {
                inRun = false;
                if (kind == K::Wake) ++f.wakes;
            }
            if (m.created_at > 0) {
                if (oldest == 0 || m.created_at < oldest) oldest = m.created_at;
                if (m.created_at > newest) newest = m.created_at;
            }
        }
        if (newest > oldest) f.span_ms = (newest - oldest) * 1000;
        return f;
    }

    static std::string stretch_key(const std::vector<api::Message>& msgs, int lo) {
        const api::Message& m = msgs[lo];
        if (!m.id.empty()) return m.id;
        if (!m.local_id.empty()) return "local:" + m.local_id;
        return "i" + std::to_string(lo);
    }

    static void stretch_toggle(AppComponent& app, const std::string& key, bool open) {
        if (key.empty()) return;
        if (open) app.expandedStretches.erase(key);
        else app.expandedStretches.insert(key);
        ++app.stretchEpoch;
        invalidate_item_geometry();
    }

    template <class KindAt>
    void stretch_row(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
                     const std::vector<api::Message>& msgs, int lo, int hi, KindAt&& kind_at,
                     float paneWidth) {
        AppComponent* app = app_singleton();
        const std::string key = stretch_key(msgs, lo);
        const hanabi::stretch::Facts f = stretch_facts(msgs, lo, hi, kind_at);
        float rowW = work_lane(paneWidth);
        if (rowW < 160.0f) rowW = 160.0f;
        auto wrap = div(ctx, mk(parent, 260 + keyIndex * 10),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("stretch_" + key));
        Entity& head = tool_row(ctx, wrap.ent(), 1, rowW, true, false, hanabi::stretch::line(f),
                                f.steps, "", f.streaming ? "running" : "", false);
        hanabi::a11y::describe(head, {.value = hanabi::stretch::line(f),
                                      .role = hanabi::a11y::Role::Button,
                                      .expanded = false});
        head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        if (app && head.get<afterhours::ui::HasClickListener>().down)
            stretch_toggle(*app, key, false);
    }

    template <class KindAt>
    void stretch_head(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
                      const std::vector<api::Message>& msgs, KindAt&& kind_at, float paneWidth) {
        AppComponent* app = app_singleton();
        const int n = static_cast<int>(msgs.size());
        const hanabi::stretch::Block b = hanabi::stretch::block_at(
            static_cast<std::size_t>(keyIndex), static_cast<std::size_t>(n),
            [&](std::size_t j) { return kind_at(static_cast<int>(j)); });
        const std::string key = stretch_key(msgs, keyIndex);
        const hanabi::stretch::Facts f =
            stretch_facts(msgs, keyIndex, static_cast<int>(b.hi), kind_at);
        float rowW = work_lane(paneWidth);
        if (rowW < 160.0f) rowW = 160.0f;
        auto wrap = div(ctx, mk(parent, 265 + keyIndex * 10),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("stretch_open_" + key));
        Entity& head = tool_row(ctx, wrap.ent(), 1, rowW, true, true, hanabi::stretch::line(f),
                                f.steps, "", "", false);
        hanabi::a11y::describe(head, {.value = hanabi::stretch::line(f),
                                      .role = hanabi::a11y::Role::Button,
                                      .expanded = true});
        head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        if (app && head.get<afterhours::ui::HasClickListener>().down)
            stretch_toggle(*app, key, true);
    }

    void tool_pile(UIContext<InputAction>& ctx, Entity& parent, int keyIndex,
                   const std::vector<api::Message>& msgs, int lo, int hi,
                   float paneWidth) {
        const int count = hi - lo - narration_rows(msgs, lo, hi);
        const std::string key = msgs[lo].id.empty()
                                    ? ("pile" + std::to_string(keyIndex))
                                    : msgs[lo].id;
        AppComponent* app = app_singleton();
        const bool open =
            app && tool_is_open(*app, key, pile_result_row(msgs, lo, hi));

        float rowW = work_lane(paneWidth);  // the work lane
        if (rowW < 160.0f) rowW = 160.0f;

        auto wrap = div(ctx, mk(parent, 260 + keyIndex * 10),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("tool_pile"));

        std::string cmd = tool_label(msgs[lo]);
        int total = count;
        std::string dur = pile_duration(msgs, lo, hi);
        std::string status = pile_status(msgs, lo, hi);
        Entity& head = tool_row(ctx, wrap.ent(), 1, rowW, true, open, cmd,
                                total, dur, status);
        head.addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (app && head.get<afterhours::ui::HasClickListener>().down) {
            tool_toggle(*app, key, open, keyIndex);
        }

        if (open) {
            auto nest = div(ctx, mk(wrap.ent(), 2),
                ComponentConfig{}
                    // Width = rowW minus its own 20px left indent, so the nest
                    // (indented sub-rows) stays INSIDE the pile instead of
                    // overflowing by the margin (percent(1.0)+left:20 was
                    // parent_width+20 -> layout-warn spam every frame).
                    .with_size(ComponentSize{pixels(rowW - 20.0f), children()})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_margin(Margin{.top = pixels(2), .bottom = pixels(4),
                                        .left = pixels(20)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("tool_nest"));
            for (int k = lo; k < hi; ++k) {
                tool_sub_row(ctx, nest.ent(), 100 + k * 4, msgs[k],
                             rowW - 20.0f);
                // Tool DETAILS: show a compact output preview under each
                // sub-row when the backend captured a result (Gabe: "we are
                // missing tool details"). A sunken mono panel with the first
                // few lines — the pile's expand reveals WHAT each call did, not
                // just that it ran. Height mirrored in tool_pile_height.
                if (!msgs[k].tool_result.empty())
                    tool_sub_output(ctx, nest.ent(), 100 + k * 4 + 1, msgs[k],
                                    rowW - 20.0f);
            }
        }
    }

    // Nested per-node sub-row: terminal icon + node label + truncated
    // sub-command + its duration + check. Very dense.
    void tool_sub_row(UIContext<InputAction>& ctx, Entity& parent, int id,
                      const api::Message& m, float rowW) {
        auto row = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW), pixels(kSubRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(8), .left = pixels(6)})
                .with_margin(Margin{.bottom = pixels(2)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("tool_subrow"));
        const api::tool_kinds::Kind subKind =
            api::tool_kinds::classify(m.subtitle);
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(14), pixels(16)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(5)})
                .with_on_draw_fg([subKind](RectangleType rr) {
                    if (subKind == api::tool_kinds::Kind::Generic)
                        draw_terminal(rr, theme::text_faint());
                    else
                        draw_tool_kind(subKind, rr, theme::text_faint());
                })
                .with_debug_name("sub_icon" +
                                 api::tool_kinds::debug_suffix(subKind)));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(
                    api::tool_kinds::display_name(m.subtitle), 10))
                .with_size(ComponentSize{pixels(64), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font("mono", theme::type::MICRO)
                .with_margin(Margin{.right = pixels(6)})
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sub_name"));
        const std::string node = tool_node(m);
        div(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(node.empty() ? "" : ("[" + node + "]"))
                .with_size(ComponentSize{pixels(92), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font("mono", theme::type::MICRO)
                .with_margin(Margin{.right = pixels(6)})
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sub_node"));
        float commandW = rowW - 14.0f - 19.0f - 70.0f - 98.0f - 116.0f;
        if (commandW < 40.0f) commandW = 40.0f;
        div(ctx, mk(row.ent(), 4),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(tool_command(m), 96))
                .with_size(ComponentSize{pixels(commandW), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font("mono", theme::type::SUBROW)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sub_cmd"));
        div(ctx, mk(row.ent(), 5),
            ComponentConfig{}
                .with_label(tool_duration(m))
                .with_size(ComponentSize{pixels(36), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Right)
                .with_margin(Margin{.right = pixels(4)})
                .with_debug_name("sub_dur"));
        {
            const hanabi::tool_pace::Row pace{m.tool_background, m.tool_status == "running",
                                              m.created_at, m.tool_timeout_ms, m.tool_check_ms};
            const char* paceMark = hanabi::tool_pace::mark(pace, capture_clock::now());
            if (*paceMark != '\0') {
                const float markW = std::ceil(theme::text_px(paceMark, theme::type::MICRO)) + 12.0f;
                div(ctx, mk(row.ent(), 8),
                    ComponentConfig{}
                        .with_label(paceMark)
                        .with_size(ComponentSize{pixels(markW), pixels(16)})
                        .with_custom_background(theme::panel_bg_2())
                        .with_border(theme::border(), pixels(1.0f))
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::MICRO)
                        .with_alignment(TextAlignment::Center)
                        .with_roundness(0.5f)
                        .with_margin(Margin{.right = pixels(6)})
                        .with_debug_name(m.tool_background ? "sub_pace_background"
                                                           : "sub_pace_slow"));
            }
        }
        const bool failed = tool_failed(m);
        div(ctx, mk(row.ent(), 6),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(m.tool_status, 10))
                .with_size(ComponentSize{pixels(58), pixels(16)})
                .with_transparent_bg()
                .with_custom_text_color(failed ? theme::tag_blocked_fg()
                                               : theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Right)
                .with_margin(Margin{.right = pixels(2)})
                .with_debug_name("sub_status"));
        if (!m.tool_status.empty()) {
            const theme::Color color = failed ? theme::tag_blocked_fg()
                                              : theme::status_active();
            div(ctx, mk(row.ent(), 7),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(12), pixels(16)})
                    .with_transparent_bg()
                    .with_on_draw_fg([color, failed](RectangleType rr) {
                        if (failed) draw_tool_fail(rr, color);
                        else afterhours::draw_circle_v(
                            {rr.x + rr.width * 0.5f, rr.y + rr.height * 0.5f},
                            2.5f, color);
                    })
                    .with_debug_name("sub_check"));
        }
    }

    // How many output lines a sub-row's detail panel shows (a peek, not a dump).
    static constexpr int kSubOutLines = 4;
    // The sub-row's lines — the same ONE list the single-tool panel uses, at
    // the sub-row's tighter cap. It was a second pair of walks over the same
    // string (count the newlines here, split them there), which is the same
    // way to be wrong the single panel had: this panel's height is mirrored in
    // tool_pile_height, so a row more than was measured moves every spacer
    // below the pile.
    static int sub_out_lines(const api::Message& m) {
        return static_cast<int>(tool_out_lines(m, kSubOutLines).size());
    }
    // The output panel's own box height (what the draw asks for).
    static float sub_out_box_h(const api::Message& m) {
        int n = sub_out_lines(m);
        if (n <= 0) return 0.0f;
        return static_cast<float>(n) * (line_pitch() - 2.0f) + 8.0f + 4.0f;
    }
    // The space that panel takes in the column: its box PLUS its own bottom
    // margin. Mirrored in tool_pile_height so the virtualization spacers line
    // up. The margin used to be left out, so every expanded sub-row measured
    // 4px shorter than it drew and a pile of them threw the column off by a
    // multiple of that. Found by the measure-vs-draw probe.
    static float sub_out_height(const api::Message& m) {
        const float box = sub_out_box_h(m);
        return box <= 0.0f ? 0.0f : box + kToolRowGap;
    }
    // Compact output preview under a pile sub-row: a sunken mono panel with the
    // first kSubOutLines of the captured tool_result — the "tool details".
    void tool_sub_output(UIContext<InputAction>& ctx, Entity& parent, int id,
                         const api::Message& m, float rowW) {
        const std::vector<std::string> lines = tool_out_lines(m, kSubOutLines);
        if (lines.empty()) return;
        auto panel = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rowW - 20.0f),
                                         pixels(sub_out_box_h(m))})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::code_bg())
                .with_border(theme::border_soft(), pixels(1.0f))
                .with_padding(Padding{.top = pixels(4), .right = pixels(8),
                                      .bottom = pixels(4), .left = pixels(10)})
                .with_margin(Margin{.bottom = pixels(4), .left = pixels(20)})
                .with_corner_radius(4.0f)
                .with_debug_name("sub_out"));
        // The rows are the vector sub_out_lines() counted, so the panel is
        // exactly as tall as what goes in it. A patch is coloured here too:
        // the edit tool usually arrives in a PILE with the calls around it,
        // which makes this — not the single-tool panel — the place its diff is
        // actually read.
        const bool isDiff = hanabi::diff::looks_like_diff(m.tool_result);
        for (size_t li = 0; li < lines.size(); ++li) {
            const std::string& line = lines[li];
            const hanabi::diff::LineKind kind =
                isDiff ? hanabi::diff::classify(line)
                       : hanabi::diff::LineKind::Context;
            auto cfg = ComponentConfig{}
                    .with_label(line.empty() ? " "
                                             : fmtutil::ellipsize(line, 90))
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(line_pitch() - 2.0f)})
                    .with_custom_text_color(
                        isDiff ? diff_line_fg(kind) : theme::text_faint())
                    .with_font("mono", theme::type::MICRO)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(diff_line_name(kind, li, "sub_out"));
            const std::optional<theme::Color> band = diff_line_bg(kind);
            if (band.has_value()) cfg = cfg.with_custom_background(*band);
            else cfg = cfg.with_transparent_bg();
            div(ctx, mk(panel.ent(), 1 + static_cast<int>(li)), cfg);
        }
    }

    // ---- Spawned sub-agent inline card -----------------------------------
    // A spawn is a Tool-role message whose tool name (subtitle) marks a
    // sub-agent launch. We detect it by name so the http adapter + mock both
    // work, and render a DISTINCT inline card (sparkle + "Spawned agent" +
    // the task) at the point in the transcript where it happened (Gabe: "add UI
    // for when a thing is spawned"), instead of a generic tool row.
    // ---------------- Thinking disclosure ----------------------------------
    //
    // The adapter marks a reasoning block by subtitle (agentcloud_client.cpp:
    // "it is not the answer"), and until now the transcript rendered it as an
    // ordinary assistant bubble — so the model's private reasoning read as
    // something it said to you, at full length, above the actual reply.
    //
    // It renders folded: one quiet row saying how much reasoning there is.
    // Open it and the text appears in the same dimmed treatment. The chevron
    // is drawn rather than typed (the font has no triangles, gap #48).
    static constexpr float kThinkingRowH = 26.0f;
    static constexpr float kThinkingInset = 22.0f;
    static constexpr float kThinkingPadBot = 8.0f;

    static bool thinking_is_blank(const api::Message& m) {
        return hanabi::thinking_tags::is_blank(hanabi::thinking_tags::unwrap(m.text));
    }

    static bool is_thinking(const api::Message& m) {
        // The kind is the answer; the subtitle is how the adapter used to say
        // it and how the http adapter and the mock's literals still do.
        return m.kind == api::EventKind::Thinking ||
               (m.role == api::Role::Assistant && m.subtitle == "thinking");
    }

    // ---- Event rows -------------------------------------------------------
    //
    // A session emits things that are not speech: a skill loading, a node
    // attaching, a delivery the platform made, the agent's own status. They
    // are NOT painted alike, deliberately — he named them separately because
    // he wants to tell them apart, and a row that says only "something
    // happened" is the same gap as no row at all. Each carries its own word,
    // its own colour and its own shape: a one-line stamp for the facts, a
    // disclosure for a delivery (which has a body worth reading), and the
    // spawn card for a sub-agent.
    static bool is_one_line_event(const api::Message& m) {
        switch (m.kind) {
            case api::EventKind::Node:
            case api::EventKind::Skill:
            case api::EventKind::Notice:
            case api::EventKind::Status:
            case api::EventKind::Plan:
            case api::EventKind::Goal:
            case api::EventKind::Unsupported: return true;
            default: return false;
        }
    }
    static bool is_delivery(const api::Message& m) {
        return m.kind == api::EventKind::Delivery;
    }

    struct EventStyle {
        const char* word;
        theme::Color tint;
    };
    static EventStyle event_style(const api::Message& m) {
        switch (m.kind) {
            case api::EventKind::Node:     return {"node", theme::status_active()};
            case api::EventKind::Skill:    return {"skill", theme::link()};
            case api::EventKind::Status:   return {"status", theme::status_review()};
            case api::EventKind::Plan:     return {"plan", theme::accent()};
            case api::EventKind::Goal:     return {"goal", theme::status_active()};
            case api::EventKind::Notice: {
                // The kind says how loudly (api/notice_kinds.h): only an
                // alert wears the alarm colour, an informational notice is
                // faint, and the rest take the highlight ink. Drawing every
                // notice red made a settings note read as a failure.
                switch (api::notice_kinds::severity(
                            api::notice_kinds::from_wire(m.subtitle))) {
                    case api::notice_kinds::Severity::Alert:
                        return {"notice", theme::destructive()};
                    case api::notice_kinds::Severity::Informational:
                        return {"notice", theme::text_faint()};
                    case api::notice_kinds::Severity::Attention:
                        return {"notice", theme::warning()};
                }
                return {"notice", theme::warning()};
            }
            case api::EventKind::Delivery: return {"delivered", theme::accent()};
            case api::EventKind::Unsupported:
                return {"unknown", theme::text_faint()};
            default:                       return {"event", theme::text_faint()};
        }
    }

    // "node · attached mac-GRQ7Y259H4" — the verb and the subject, in that
    // order, because the verb is what changed and the subject is which one.
    static std::string event_line(const api::Message& m) {
        switch (m.kind) {
            case api::EventKind::Node:
                return m.text + "  " + m.subtitle;
            case api::EventKind::Skill:
                return m.subtitle;
            case api::EventKind::Status:
                return m.text.empty() ? m.subtitle : m.subtitle + "  " + m.text;
            case api::EventKind::Notice:
                // The kind's own heading, then the message (api/notice_kinds.h);
                // an unruled kind keeps the message alone.
                return api::notice_kinds::display_line(m.subtitle, m.text);
            default:
                return m.text.empty() ? m.subtitle : m.text;
        }
    }

    static constexpr float kEventRowH = 20.0f;
    static constexpr float kEventRowGap = 4.0f;
    static constexpr float kEventInset = 8.0f;

    static float event_row_height() {
        return kEventRowH + 2.0f * kEventRowGap;
    }

    // The class word in its own colour, then the fact in the body colour, as
    // ONE label. `with_styled_label` takes coloured runs and sets the label to
    // their concatenation, so the row measures, aligns and overflows like any
    // other label -- a two-child row with a fixed-width first column would
    // have to guess that width in pixels and would drift with the font.
    static std::vector<afterhours::ui::TextSpan> event_spans(
        const api::Message& m) {
        const EventStyle st = event_style(m);
        return {{std::string(st.word) + "   ", st.tint},
                {fmtutil::ellipsize(event_line(m), 110),
                 theme::text_secondary()}};
    }

    void render_event_row(UIContext<InputAction>& ctx, Entity& parent,
                          int index, const api::Message& m, float colW) {
        div(ctx, mk(parent, 3600 + index * 10),
            ComponentConfig{}
                .with_styled_label(event_spans(m))
                .with_size(ComponentSize{pixels(colW - kEventInset),
                                         pixels(kEventRowH)})
                .with_margin(Margin{.top = pixels(kEventRowGap),
                                    .bottom = pixels(kEventRowGap),
                                    .left = pixels(kEventInset)})
                .with_transparent_bg()
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("event_row"));
    }

    // A delivery has a BODY — a child's settlement, a peer session's message,
    // a subscription's payload — so it folds like reasoning does rather than
    // being ellipsized into a stamp. Its head names the source and, when the
    // wire said so, whether it actually landed.
    static std::string delivery_head(const api::Message& m) {
        std::string head = m.subtitle.empty() ? std::string("delivery")
                                              : m.subtitle;
        if (!m.tool_status.empty()) head += "  \xc2\xb7  " + m.tool_status;
        return head;
    }
    static std::string delivery_key(const api::Message& m, int index) {
        return m.id.empty() ? ("deliv" + std::to_string(index)) : ("d" + m.id);
    }
    static float delivery_height(AppComponent& app, const api::Message& m,
                                 int index, float colW) {
        if (app.expandedThinking.count(delivery_key(m, index)) == 0)
            return event_row_height();
        return event_row_height() +
               rich_body_h(strip_inline_md(m.text),
                           colW - kEventInset - kThinkingInset) +
               kThinkingPadBot;
    }

    void render_delivery_row(UIContext<InputAction>& ctx, Entity& parent,
                             int index, const api::Message& m,
                             AppComponent& app, float colW) {
        const std::string key = delivery_key(m, index);
        const bool open = app.expandedThinking.count(key) != 0;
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
            if (open) app.expandedThinking.erase(key);
            else app.expandedThinking.insert(key);
            invalidate_item_geometry(index);
        }

        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(14), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([open](RectangleType r) {
                    hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
                })
                .with_debug_name("delivery_chev"));

        div(ctx, mk(head.ent(), 2),
            ComponentConfig{}
                .with_styled_label(
                    {{std::string(st.word) + "   ", st.tint},
                     {fmtutil::ellipsize(delivery_head(m), 90),
                      theme::text_secondary()}})
                .with_size(ComponentSize{pixels(colW - kEventInset - 14.0f),
                                         pixels(18)})
                .with_transparent_bg()
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("delivery_summary"));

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

    static bool is_element(const api::Message& m) {
        return m.kind == api::EventKind::Element;
    }
    static constexpr float kElementProvenanceH = 16.0f;
    static constexpr float kElementBodyGap = 2.0f;
    static float element_text_w(float colW) {
        return colW - kEventInset - kThinkingInset;
    }
    static std::string element_body(const api::Message& m) {
        return m.text.empty() ? api::elements::heading(m.element()) : m.text;
    }
    // The fence chart entry for an element Chart's plot, when its data
    // parsed (api/element_chart.h carried it as fence JSON).
    static std::shared_ptr<const ChartEntry> element_chart_entry(const api::Message& m) {
        if (m.element().chart_source.empty()) return nullptr;
        auto e = chart_entry(m.element().chart_source);
        return e && e->parse.ok() ? e : nullptr;
    }
    // The element renderer's host: what only the transcript owns. The
    // pieces themselves live in element_renderer.h.
    element_ui::Host element_host(int index = -1) {
        element_ui::Host h;
        AppComponent* app = app_singleton();
        Pane* pane = painting_pane();
        if (app != nullptr) {
            h.client = app->client;
            if (pane != nullptr && pane->openSession) {
                h.session_id = pane->openSession->summary.id;
                h.session_page = model::web_url_for(app->webBaseUrl, h.session_id);
                h.origin = model::web_base_for(app->webBaseUrl);
                if (h.origin.empty()) {
                    h.origin = std::string("https://") + api::agentcloud_hosts::kWebOrigin;
                    h.session_page = h.origin + "/" + h.session_id;
                }
                h.advertised = pane->openSession->elements_advertised;
                h.owner = api::access_is_owner(pane->openSession->access);
                h.sends = pane->openSession->element_sends;
            }
        }
        h.markdown_h = [](const std::string& text, float w) { return rich_body_h(text, w); };
        h.markdown = [this](UIContext<InputAction>& ctx, Entity& parent,
                            const std::string& text, float w) {
            render_rich_body(ctx, parent, text, w);
        };
        h.dirty = [index] { invalidate_item_geometry(index); };
        h.open_url = [](const std::string& url) { hanabi::links::open(url); };
        h.frame = pointer_state().frame;
        return h;
    }
    std::shared_ptr<const api::elements::CardPlan> element_plan(
        const api::Message& m, const element_ui::Host& h) {
        if (m.element().tree_json.empty()) return nullptr;
        const bool broker = h.client && h.client->supports_web_routes();
        return api::elements::plan_cache().plan(
            h.session_id, m.element().instance, m.element().revision,
            m.element().tree_json, {broker, h.owner});
    }
    float element_height(const api::Message& m, float colW) {
        // An annotated tree draws piece by piece; anything else keeps the
        // projection reading below exactly as it was.
        element_ui::Host host = element_host();
        if (const auto plan = element_plan(m, host)) {
            element_ui::Renderer r(host, m.element(), nullptr);
            return r.card(*plan, colW - kEventInset - kThinkingInset, {},
                          theme::panel_bg()) + kThinkingPadBot;
        }
        const std::string prov = api::elements::provenance(m.element());
        float h = event_row_height() + (prov.empty() ? 0.0f : kElementProvenanceH) +
                  kElementBodyGap + kThinkingPadBot;
        if (const auto ce = element_chart_entry(m)) return h + chart_block_h(*ce->parse.spec);
        const int lines = ask_wrap_lines(element_body(m), element_text_w(colW));
        return h + (lines > 0 ? prose_h(lines) : 0.0f);
    }

    void render_element_row(UIContext<InputAction>& ctx, Entity& parent,
                            int index, const api::Message& m, float colW) {
        const std::string head_text = api::elements::heading(m.element());
        const std::string prov = api::elements::provenance(m.element());
        const std::string body_text = element_body(m);
        const float textW = element_text_w(colW);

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
        {
            element_ui::Host h = element_host(index);
            if (const auto plan = element_plan(m, h)) {
                static std::set<std::string> logged;
                const std::string line = api::elements::rung_log(*plan);
                if (logged.insert(h.session_id + m.element().instance +
                                  std::to_string(m.element().revision)).second)
                    std::fprintf(stderr, "%s\n", line.c_str());
                auto body = div(ctx, mk(wrap.ent(), 3),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(textW), children()})
                        .with_flex_direction(FlexDirection::Column)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_margin(Margin{.bottom = pixels(kThinkingPadBot),
                                            .left = pixels(kThinkingInset)})
                        .with_transparent_bg().with_roundness(0.0f)
                        .with_debug_name("element_body"));
                element_ui::Renderer r(h, m.element(), &ctx);
                r.card(*plan, textW, {&body.ent(), 0.0f, 0.0f}, theme::panel_bg());
                return;
            }
        }

        div(ctx, mk(wrap.ent(), 1),
            ComponentConfig{}
                .with_styled_label(
                    {{std::string("element   "), theme::accent()},
                     {fmtutil::ellipsize(head_text, 90), theme::text_secondary()}})
                .with_size(ComponentSize{pixels(colW - kEventInset),
                                         pixels(event_row_height())})
                .with_transparent_bg()
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("element_head"));

        if (!prov.empty()) {
            div(ctx, mk(wrap.ent(), 2),
                ComponentConfig{}
                    .with_label(fmtutil::ellipsize(prov, 110))
                    .with_size(ComponentSize{pixels(textW), pixels(kElementProvenanceH)})
                    .with_margin(Margin{.left = pixels(kThinkingInset)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("element_provenance"));
        }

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
        render_ask_wrapped(ctx, body.ent(), 1, body_text,
                           ask_wrap_lines(body_text, textW), textW, line_pitch(),
                           theme::text_primary(), "element_line",
                           true, line_gap());
    }

    // The fold's own comment has always said this row is "one quiet row
    // saying how much reasoning there is", and the label was the constant
    // "Thought for a moment" — the same six words above four lines of
    // reasoning and above four hundred. Six seconds of thought and six
    // minutes of it are different facts about the turn, and a reader deciding
    // whether to open the fold has nothing else to decide on.
    static std::string thinking_summary(const api::Message& m) {
        return hanabi::thinking_elapsed::summary(m.text, m.thinking_duration_ms);
    }

    // ---- The compaction divider ------------------------------------------
    // A full-width rule–label–rule at the point in the transcript where
    // earlier messages are being, or were, summarized. Two states of one row:
    // RUNNING ("Summarizing earlier messages… 3m 01s · 9.9k tokens", the
    // elapsed counted from the server's anchor) and COMPLETE ("Earlier
    // messages summarized", the summary behind the row's own disclosure).
    // The rule is drawn and the word is a real text element, for the reasons
    // run_outcome_divider gives.
    static bool is_compaction(const api::Message& m) {
        return m.kind == api::EventKind::Compaction;
    }

    static bool is_artifact(const api::Message& m) {
        return m.kind == api::EventKind::Artifact;
    }
    static constexpr float kArtifactImageMaxW = 640.0f;
    static constexpr float kArtifactImageMaxH = 420.0f;
    static constexpr float kArtifactImageGapTop = 6.0f;
    static constexpr float kArtifactImageGapBot = 6.0f;

    static float artifact_inner_width(float colW) {
        return std::max(40.0f, colW - kEventInset - kThinkingInset);
    }
    static float artifact_image_width(float colW) {
        return std::min(kArtifactImageMaxW, artifact_inner_width(colW));
    }
    static constexpr float kArtifactAudioH = 30.0f;
    static bool artifact_playable(const api::Message& m) {
        return m.artifact().is_audio() && m.artifact().fetch == api::ArtifactFetch::Ready &&
               !m.artifact().local_path.empty();
    }
    static float artifact_height(const api::Message& m, float colW) {
        float h = event_row_height();
        if (m.artifact().hidden) return h;
        if (artifact_playable(m)) return h + kArtifactAudioH + kArtifactImageGapBot;
        if (m.artifact().is_image() && !m.image_path.empty() &&
            hanabi::inline_image::available(m.image_path))
            h += kArtifactImageGapTop +
                 hanabi::inline_image::fitted_height(
                     m.image_path, artifact_image_width(colW),
                     kArtifactImageMaxH) +
                 kArtifactImageGapBot;
        return h;
    }
    void render_artifact_row(UIContext<InputAction>& ctx, Entity& parent,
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
            case api::ArtifactFetch::Idle:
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
                .with_roundness(0.0f)
                .with_debug_name("artifact_head"));
        // Cmd+click opens the artifact on the WEB app's own page for it, at
        // this row's version (the reference's 0.8.9). Only Cmd: a plain click keeps
        // doing what it did (an image opens full size from its picture), and
        // with no web base configured there is nowhere to send it.
        if (app.pane().openSession) {
            const std::string webUrl = model::artifact_web_url_for(
                app.webBaseUrl, app.pane().openSession->summary.id,
                m.artifact().id, m.artifact().version);
            const std::string previewKind =
                m.artifact().fetch == api::ArtifactFetch::Ready && !m.artifact().local_path.empty()
                    ? hanabi::artifact_policy::preview_kind(m.artifact().media_type, m.artifact().file)
                    : std::string();
            if (!webUrl.empty() || !previewKind.empty()) {
                Entity& headEnt = head.ent();
                headEnt.addComponentIfMissing<afterhours::ui::HasClickListener>(
                    [](Entity&) {});
                if (!previewKind.empty() && headEnt.has<afterhours::ui::HasCursor>())
                    headEnt.get<afterhours::ui::HasCursor>().cursor = afterhours::ui::CursorType::Pointer;
                const bool pressed = headEnt.get<afterhours::ui::HasClickListener>().down;
                if (pressed && hanabi::keys::cmd_or_ctrl_down() && !webUrl.empty()) {
                    hanabi::links::open(webUrl);
                } else if (pressed && !previewKind.empty()) {
                    if (app.viewerImagePath.empty()) {
                        app.viewerFocusBefore = hanabi::native_menu::viewer_focus_before(
                            static_cast<long long>(ctx.focus_id), static_cast<long long>(headEnt.id),
                            app.focusBeforeLastPress);
                        app.viewerOpenerEntity = static_cast<long long>(headEnt.id);
                    }
                    app.viewerImagePath = m.artifact().local_path;
                    app.viewerImageName = name;
                    app.viewerPreviewKind = previewKind;
                    app.viewerPreviewBytes = m.artifact().size_bytes;
                }
            }
        }

        if (m.artifact().hidden) return;
        // An audio clip plays from its row (kt-nmbp): Play / Pause, a bar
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
                    .with_font_size(theme::type::SM)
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
                    .with_label(" ")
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
                app.viewerImagePath = ip;
                app.viewerImageName = name;
            }
            return;
        }
    }
    static const char* row_zone(model::RowGeom::Kind kind) {
        switch (kind) {
            case model::RowGeom::Spawn: return "render.row.spawn";
            case model::RowGeom::ToolPile: return "render.row.tool_pile";
            case model::RowGeom::Stretch: return "render.row.stretch";
            case model::RowGeom::ToolBlock: return "render.row.tool";
            case model::RowGeom::Delivery: return "render.row.delivery";
            case model::RowGeom::Compaction: return "render.row.compaction";
            case model::RowGeom::Artifact: return "render.row.artifact";
            case model::RowGeom::Element: return "render.row.element";
            case model::RowGeom::Event: return "render.row.event";
            case model::RowGeom::RunOutcome: return "render.row.outcome";
            case model::RowGeom::Thinking: return "render.row.thinking";
            case model::RowGeom::System: return "render.row.system";
            case model::RowGeom::Bubble:
            case model::RowGeom::KindCount: break;
        }
        return "render.row.bubble";
    }
    static std::string compaction_key(const api::Message& m, int index) {
        return m.id.empty() ? ("compaction" + std::to_string(index)) : m.id;
    }
    static constexpr float kCompactionRowH = 22.0f;
    static constexpr float kCompactionGapTop = 3.0f;
    // The summary sits 12px in from the rules, as the reference's own does,
    // and breathes below so the next bubble does not sit on its last line.
    static constexpr float kCompactionSummaryInset = 12.0f;
    static constexpr float kCompactionSummaryPadBot = 6.0f;
    static constexpr float kCompactionLabelGap = 8.0f;  // rule -> label -> rule
    static constexpr float kCompactionGlyphW = 14.0f;

    static float compaction_row_height() {
        return kCompactionGapTop + kCompactionRowH;
    }
    static float compaction_summary_width(float colW) {
        return colW - kCompactionSummaryInset;
    }
    // Measured with the library's own wrapper at the width the label will be
    // drawn in, less the 10px the renderer insets text by (gap #85), so the
    // spacer the index reserves is the height the block paints.
    static float compaction_summary_height(const std::string& summary,
                                           float colW) {
        if (summary.empty()) return 0.0f;
        const auto m = afterhours::ui::measure_text_wrapped(
            summary, text_wrap_width(compaction_summary_width(colW)),
            afterhours::ui::UIComponent::DEFAULT_FONT, theme::type::XS);
        return m.height + kCompactionSummaryPadBot;
    }
    // Measure and draw read this one function, so a fold cannot desync the
    // virtualization spacers from what is painted.
    static float compaction_height(AppComponent& app, const api::Message& m,
                                   int index, float colW) {
        float h = compaction_row_height();
        if (!m.text.empty() &&
            app.expandedCompaction.count(compaction_key(m, index)) != 0)
            h += compaction_summary_height(m.text, colW);
        return h;
    }

    // The row itself: rule, [glyph] label, rule. `open` is a tri-state for the
    // glyph -- <0 none (running, or nothing to open), 0 a closed chevron,
    // 1 an open one. Returns the label group so a caller can hang a click on
    // it; the rules are slack and never a target.
    template <typename Glyph>
    static afterhours::ui::imm::ElementResult compaction_divider_row(UIContext<InputAction>& ctx,
                                                Entity& parent, int id,
                                                const std::string& label,
                                                theme::Color ink, float rowW,
                                                bool showGlyph, Glyph&& glyph,
                                                const char* debugName) {
        float lw = 30.0f;
        if (auto* fm = afterhours::EntityHelper::get_singleton_cmp<
                afterhours::ui::FontManager>())
            lw = afterhours::measure_text(fm->get_active_font(), label.c_str(),
                                          theme::type::MICRO, 1.0f)
                     .x;
        // The renderer insets a label kTextInset each side (gap #85, named
        // upstream in cc26cbc); the label box is sized to the words plus that
        // inset so the rules meet it at the reference's 8px gap rather than at
        // the box's dead margin.
        const float labelBoxW = lw + 2.0f * afterhours::ui::kTextInset;
        const float groupW = labelBoxW + (showGlyph ? kCompactionGlyphW : 0.0f);
        auto row = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kCompactionRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_margin(Margin{.top = pixels(kCompactionGapTop)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(debugName));
        // Explicit widths, never percent(1.0): a percent child in a NoWrap row
        // resolves against the whole ROW and shoves its siblings out (gap #53).
        float ruleW = (rowW - groupW - 2.0f * kCompactionLabelGap) * 0.5f;
        if (ruleW < 8.0f) ruleW = 8.0f;
        const auto rule = [&](int childId) {
            div(ctx, mk(row.ent(), childId),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(ruleW),
                                             pixels(kCompactionRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([](RectangleType r) {
                        const float cy = r.y + r.height * 0.5f;
                        afterhours::draw_line_ex(
                            afterhours::vec2{r.x, cy},
                            afterhours::vec2{r.x + r.width, cy}, 1.0f,
                            transcript_rule());
                    })
                    .with_debug_name("compaction_rule"));
        };
        rule(1);
        auto group = div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(groupW + 2.0f * kCompactionLabelGap),
                                         pixels(kCompactionRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("compaction_group"));
        if (showGlyph)
            div(ctx, mk(group.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kCompactionGlyphW),
                                             pixels(kCompactionRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg(std::forward<Glyph>(glyph))
                    .with_debug_name("compaction_glyph"));
        div(ctx, mk(group.ent(), 2),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(labelBoxW),
                                         pixels(kCompactionRowH)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Center)
                .with_roundness(0.0f)
                .with_debug_name("compaction_label"));
        rule(3);
        return group;
    }

    // COMPLETE: the durable marker. A click on the words opens the summary
    // that stands in for the earlier messages; the rules are not a target.
    void render_compaction_divider(UIContext<InputAction>& ctx, Entity& parent,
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
        div(ctx, mk(wrap.ent(), 2),
            ComponentConfig{}
                .with_label(m.text)
                .with_size(ComponentSize{
                    pixels(bodyW),
                    pixels(compaction_summary_height(m.text, colW) -
                           kCompactionSummaryPadBot)})
                .with_margin(Margin{.left = pixels(kCompactionSummaryInset),
                                    .bottom = pixels(kCompactionSummaryPadBot)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::XS)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("compaction_summary"));
    }

    // RUNNING: the ephemeral, read off the worker's atomics this frame. The
    // clock is the capture clock so a frozen screenshot photographs the
    // number the fixture asked for; unpinned it is the wall clock, in whole
    // seconds, which is the resolution the label prints.
    void render_compacting_divider(UIContext<InputAction>& ctx, Entity& parent,
                                   int index,
                                   const AppComponent::TransferShared& t,
                                   float colW) {
        api::compaction::Progress p;
        p.started_at_unix_ms = t.compactStartedAtMs.load();
        p.output_tokens = t.compactOutputTokens.load();
        const int64_t nowMs = capture_clock::now() * 1000;
        const theme::Color ink = theme::accent();
        compaction_divider_row(
            ctx, parent, 3700 + index * 10 + 5,
            api::compaction::running_label(p, nowMs), ink, colW, true,
            [ink](RectangleType r) {
                // Two chevrons pointing at each other: the earlier messages
                // being pressed into a summary.
                RectangleType top{r.x, r.y + r.height * 0.5f - 6.0f, r.width, 6.0f};
                RectangleType bot{r.x, r.y + r.height * 0.5f, r.width, 6.0f};
                hanabi::glyph::chevron(top, false, ink, 2.6f);
                hanabi::glyph::chevron(bot, true, ink, 2.6f);
            },
            "compacting_divider");
    }

    static std::string thinking_key(const api::Message& m, int index) {
        return m.id.empty() ? ("think" + std::to_string(index)) : m.id;
    }

    // Measure and draw read this one function, so a fold cannot desync the
    // virtualization spacers from what is painted.
    static float thinking_height(AppComponent& app, const api::Message& m,
                                 int index, float colW) {
        if (app.expandedThinking.count(thinking_key(m, index)) == 0)
            return kThinkingRowH;
        return kThinkingRowH +
               rich_body_h(strip_inline_md(m.text),
                           work_lane(colW) - kEventInset - kThinkingInset) +
               kThinkingPadBot;
    }

    void render_thinking_block(UIContext<InputAction>& ctx, Entity& parent,
                               int index, const api::Message& m,
                               AppComponent& app, float columnW) {
        // Thinking keeps to the work lane, as thinking_height measures it.
        const float colW = work_lane(columnW);
        const std::string key = thinking_key(m, index);
        const bool open = app.expandedThinking.count(key) != 0;

        auto wrap = div(ctx, mk(parent, 3400 + index * 10),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(colW - kEventInset), children()})
                .with_margin(Margin{.left = pixels(kEventInset)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("thinking_block"));

        auto head = div(ctx, mk(wrap.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(colW - kEventInset),
                                         pixels(kThinkingRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.3f)
                .with_debug_name("thinking_head"));
        head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (head.ent().get<afterhours::ui::HasClickListener>().down) {
            if (open) app.expandedThinking.erase(key);
            else app.expandedThinking.insert(key);
            invalidate_item_geometry(index);
        }

        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(14), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([open](RectangleType r) {
                    hanabi::glyph::chevron(r, !open, theme::text_faint(), 3.2f);
                })
                .with_debug_name("thinking_chev"));

        div(ctx, mk(head.ent(), 2),
            ComponentConfig{}
                .with_label(thinking_summary(m))
                .with_size(ComponentSize{children(), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("thinking_summary"));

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
                .with_debug_name("thinking_body"));
        render_rich_body(ctx, body.ent(), strip_inline_md(m.text),
                         colW - kEventInset - kThinkingInset);
    }

    static bool is_spawn_tool(const api::Message& m) {
        // A spawn the FOLD recognized: three events (intent, spawned,
        // settled) already collapsed into one row carrying the child's title
        // and its outcome. That is the real thing; the tool-name list below
        // is the guess that came before it and only ever fired on the mock —
        // the tool a real session calls is `subagent__spawn`, which was not
        // in it, which is why "i dont see any subagents".
        if (m.kind == api::EventKind::SubAgent) return true;
        if (m.role != api::Role::Tool) return false;
        const std::string& n = m.subtitle;
        return n == "subagent__spawn" || n == "spawn_agent" || n == "spawn" ||
               n == "Task" || n == "task" || n == "sub_agent" ||
               n == "spawn_sub_agent";
    }
    static constexpr float kSpawnCardH = 38.0f;
    static float spawn_card_height() {
        return kToolRowGap + kSpawnCardH + kToolRowGap;
    }
    void render_spawn_card(UIContext<InputAction>& ctx, Entity& parent,
                           int index, const api::Message& m, float paneWidth) {
        float rowW = paneWidth;
        if (rowW < 160.0f) rowW = 160.0f;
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
                .with_margin(Margin{.top = pixels(kToolRowGap),
                                    .bottom = pixels(kToolRowGap)})
                .with_padding(Padding{.top = pixels(0), .right = pixels(12),
                                      .bottom = pixels(0), .left = pixels(12)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("spawn_card"));

        // Sparkle icon (sub-agent). Uses the same sprite as the brand mark.
        div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(18), pixels(18)})
                .with_transparent_bg()
                .with_margin(Margin{.right = pixels(10)})
                .with_on_draw_fg([](RectangleType r) {
                    if (!hanabi::icons::draw_at("brand", r.x + r.width * 0.5f,
                                                r.y + r.height * 0.5f, 14.0f,
                                                theme::accent())) {
                        afterhours::draw_text("\xe2\x9c\xa6", r.x + 3.0f,
                                              r.y + 3.0f, 14.0f,
                                              theme::accent());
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
                .with_roundness(0.0f)
                .with_debug_name("spawn_task"));

        // Trailing status dot (running amber / done green / failed red).
        theme::Color dotC =
            failed ? theme::tag_blocked_fg()
                   : (m.tool_status == "completed" ? theme::status_active()
                                                   : theme::status_idle());
        div(ctx, mk(card.ent(), 3),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(16), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([dotC](RectangleType rr) {
                    afterhours::draw_circle_v(
                        {rr.x + rr.width - 6.0f, rr.y + rr.height * 0.5f}, 3.0f,
                        dotC);
                })
                .with_debug_name("spawn_status"));
    }

    // A lone Tool message: one dense collapsed tool row (not expandable).
    void render_tool_block(UIContext<InputAction>& ctx, Entity& parent,
                           int index, const api::Message& m, float paneWidth) {
        float rowW = work_lane(paneWidth);  // the work lane
        if (rowW < 160.0f) rowW = 160.0f;
        AppComponent* app = app_singleton();
        const std::string key = m.id.empty() ? "" : m.id;
        const bool expandable = tool_block_expandable(m);
        const bool open =
            expandable && app && !key.empty() && tool_is_open(*app, key, m);
        // A single tool call is now clickable to reveal its captured output
        // (tool_result), exactly like a pile expands to its sub-rows. The
        // chevron shows only when there's something to expand.
        // Single tool row: prefix the node ("[cli:aspen] cmd") when known, same
        // as the pile header (Gabe: "[cli:aspen] cd …"). Empty for local/unknown.
        const std::string oneCmd = tool_label(m);
        const bool narration = is_narration(m);
        Entity& head = tool_row(ctx, parent, 200 + index * 10, rowW,
                                /*expandable=*/expandable, open,
                                oneCmd, 1, narration ? std::string() : tool_duration(m),
                                narration && m.tool_status != "running" ? std::string() : m.tool_status,
                                /*showCount=*/false,
                                api::tool_kinds::classify(m.subtitle));
        head.addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&) {});
        offer_message_menu(ctx, head, m);
        if (expandable && app && !key.empty()) {
            if (head.get<afterhours::ui::HasClickListener>().down) {
                tool_toggle(*app, key, open, index);
            }
        }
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
                    .with_margin(Margin{.bottom = pixels(kToolRowGap)})
                    .with_roundness(0.3f)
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
            for (size_t li = 0; li < outLines.size(); ++li) {
                const std::string& ln = outLines[li];
                const hanabi::diff::LineKind kind =
                    isDiff ? hanabi::diff::classify(ln)
                           : hanabi::diff::LineKind::Context;
                auto cfg = ComponentConfig{}
                        .with_label(ln.empty() ? " " : ln)
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(line_pitch())})
                        .with_custom_text_color(diff_line_fg(kind))
                        .with_font("mono", theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        // Named by what the line IS, so a scripted test can
                        // address "the second added line" — the classification
                        // is not otherwise observable from outside (the
                        // harness can assert geometry and text, never colour).
                        .with_debug_name(diff_line_name(kind, li));
                // A wash behind the whole row, not just the glyphs: a changed
                // line should be findable by scanning the block, which is what
                // a coloured band does and a coloured word does not.
                const std::optional<theme::Color> band = diff_line_bg(kind);
                if (band.has_value()) cfg = cfg.with_custom_background(*band);
                else cfg = cfg.with_transparent_bg();
                div(ctx, mk(outCol.ent(), 1 + static_cast<int>(li)), cfg);
            }
        }
    }

};

}  // namespace ecs
