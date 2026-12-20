#pragma once

// Renders the single collapsible sidebar.
//
//   Unfolded (full): a bare strip of window-drag space where the OS traffic
//     lights sit → a "VIEWS" section header with a panel toggle at its right →
//     six view rows on a 32px pitch → a rule → search + filter → one FLAT
//     activity-ordered session list → a footer (version left, actions right).
//   Folded (thin rail): icon-only smart views + a collapse/expand toggle in
//     the header. A blocked-count badge sits on the rail.
//
// The unfolded geometry is measured off Puffin (~/w/vis/PUFFIN_SPEC.md) and the
// numbers live in the kSb* constants below; change them there, not inline.
//
// Clicking a smart view swaps the main pane (SmartView). Clicking a thread row
// requests that thread be opened in a tab (handled by TabBarSystem/Loader).
// The collapse toggle flips layout.sidebarCollapsed; Cmd+B does the same.

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "../ui/sidebar_query.h"
#include "../test_hooks.h"
#include "../settings.h"
#include "../ui/session_theme.h"
#include "../util/clipboard.h"
#include "../ui/link_detect.h"
#include "../util/prof.h"
#include "../version.h"
#include "../util/ellipsize.h"
#include "../util/format.h"
#include "../ui/snooze_menu.h"
#include "../native_snooze_prompt.h"
#include "../util/capture_clock.h"
#include "../util/prof.h"
#include "../util/text_cache.h"
#include "../util/text_epoch.h"
#include "../ui/accessibility.h"
#include "../ui/context_menu.h"
#include "../ui/control_state.h"
#include "pointer_state_system.h"
#include "../ui/icons.h"
#include "../ui/secondary_surface.h"
#include "../ui/snippet_highlight.h"
#include "../ui/status_mark.h"
#include <afterhours/src/plugins/ui/text_input/text_input.h>
#include "sidebar_buckets.h"
#include "surface_tabs.h"
#include "folder_state.h"
#include "line_draw_state.h"
#include "subagent_parent_index.h"
#include "sidebar_rail.h"
#include "keyboard_focus.h"
#include "../api/disk_cache.h"
#include "thread_model.h"
#include "tab_model.h"
#include "sidebar_footer_status.h"
#include "child_rows.h"
#include "sidebar_hysteresis.h"
#include "settings_system.h"
#include "../ui/transcript_copy.h"
#include "../ui/share.h"
#include "../ui/read_cursor.h"
#include "../keys.h"
#include "../util/latency.h"
#include "text_edit_actions.h"
#include "ui_imports.h"

namespace ecs {

struct SidebarSystem : afterhours::System<UIContext<InputAction>> {
    void for_each_with(Entity&, UIContext<InputAction>& ctx, float dt) override {
        auto* layout = find_singleton<LayoutComponent>();
        auto* app = find_singleton<AppComponent>();
        if (!layout || !app) return;
        // The rail's hover clock: frame time, or a fixed 1/60 s a frame under
        // the scripted harness (the tooltip's own rule), so a 0.2 s rest is a
        // number of frames a script can wait for.
        railClock_ += hanabi::test_hooks::tip_fixed_clock() ? 1.0 / 60.0 : static_cast<double>(dt);
        sweep_row_phases();

        // text_input takes its TEXT colour from theme.font, which is global
        // (afterhours_gaps.md #105: ctx.theme is one struct read at render
        // time, so a per-widget colour cannot reach it). Point the theme at
        // hanabi tokens so the search field's text uses our palette. The
        // background is the caller's to choose -- upstream honours it -- and
        // the field below asks for none, because the pill around it is the
        // surface.
        ctx.theme.secondary = theme::chrome::raised();
        ctx.theme.surface = theme::chrome::raised();
        ctx.theme.font = theme::text_primary();
        // The search field's placeholder colour has to be smuggled through
        // the THEME: font_muted is the colour text_input reads for a
        // placeholder, and there is no per-widget knob for it
        // (afterhours_gaps.md #105). ctx.theme is a single global struct read at RENDER
        // time, not at build time, so this is not scoped to this system --
        // setting it here brightens every muted label in the frame unless the
        // next system re-asserts its own. MainPaneSystem now does; measured,
        // because when it did not the main pane's score moved 0.14 points on
        // a change that touched only the sidebar (gap #90).
        ctx.theme.font_muted = theme::text_secondary();

        if (!app->subagentSidebarSeeded) {
            app->subagentSidebarOpen =
                Settings::get().get_subagent_sidebar_open();
            app->requestSubagentRefresh = app->subagentSidebarOpen;
            app->subagentSidebarSeeded = true;
        }

        hanabi::status_mark::mm3_on() = Settings::get().get_icon_set() == "mm3";
        const auto star_id = !app->requestToggleStar.empty() ? app->requestToggleStar
                                                             : app->requestSetStarId;
        if (!star_id.empty()) {
            const bool directed = app->requestToggleStar.empty();
            for (auto& s : app->sessions) {
                if (s.id == star_id) {
                    const bool starred = directed ? app->requestSetStarTo : !s.starred;
                    model::set_thread_pinned(*app, find_singleton<TabStripComponent>(), s.id,
                                             starred);
                    app->raise_toast(starred ? "Thread pinned" : "Thread unpinned", s.id,
                                     AppComponent::ToastUndo::Star);
                    break;
                }
            }
            app->requestToggleStar.clear();
            app->requestSetStarId.clear();
        }

        // Apply a pending archive toggle, in the same single-writer spot and
        // for the same reason: the Archived count and every view's membership
        // must agree on the very next render. The overlay is what moves, not
        // the backend's own state, so a later list fetch cannot undo it.
        const auto archive_id = !app->requestToggleArchive.empty() ? app->requestToggleArchive
                                                                  : app->requestSetArchiveId;
        if (!archive_id.empty()) {
            const bool directed = app->requestToggleArchive.empty();
            for (auto& s : app->sessions) {
                if (s.id != archive_id) continue;
                const bool was = model::is_archived(s);
                const bool nowArchived = directed ? app->requestSetArchiveTo : !was;
                if (nowArchived != was) {
                    if (app->archivePrior.count(s.id) == 0) app->archivePrior[s.id] = s.archive_override;
                    app->apply_archived(s.id, nowArchived);
                    Settings::get().set_archived(s.id, nowArchived);
                    app->queue_archive_write(s.id, nowArchived);
                    if (!directed)
                        app->raise_toast(nowArchived ? "Session archived"
                                                     : "Session unarchived",
                                         s.id, AppComponent::ToastUndo::Archive);
                }
                break;
            }
            app->requestToggleArchive.clear();
            app->requestSetArchiveId.clear();
        }

        // Apply a pending mute toggle, in the same single-writer spot and for
        // the same reason: the notification gate reads s.muted off this vector
        // on the very next frame, so a bell click has to land before then.
        if (!app->requestToggleMute.empty()) {
            for (auto& s : app->sessions) {
                if (s.id == app->requestToggleMute) {
                    const bool muted = !s.muted;
                    app->apply_muted(s.id, muted);
                    Settings::get().set_muted(s.id, muted);
                    app->raise_toast(
                        muted ? "Session muted" : "Session unmuted", s.id,
                        AppComponent::ToastUndo::Mute);
                    break;
                }
            }
            app->requestToggleMute.clear();
        }

        // Seed the manual row order from the durable copy, once. After this the
        // in-memory map is the live one and every drop writes through, so the
        // settings file and the screen never disagree.
        if (!app->rowOrderSeeded) {
            app->rowOrder = Settings::get().get_all_row_order();
            app->rowOrderSeeded = true;
            ++app->rowOrderRevision;
        }

        // Forget a folder's manual order (row menu -> "Reset order"): the rows
        // fall back to activity order on the very next render.
        if (!app->requestResetRowOrder.empty()) {
            app->rowOrder.erase(app->requestResetRowOrder);
            ++app->rowOrderRevision;
            Settings::get().set_row_order(app->requestResetRowOrder, {});
            app->requestResetRowOrder.clear();
        }

        // A press that never passed the drag threshold was a click. Drop the
        // candidate once the button is up so nothing later reads it as a drag —
        // but not on the release frame itself, which is when render_group
        // resolves a real drop.
        if (!ctx.mouse.left_down && !ctx.mouse.just_released &&
            !app->rowDrag.sessionId.empty())
            app->rowDrag = AppComponent::RowDrag{};

        Entity& uiRoot = ui_imm::getUIRootEntity();
        const auto& r = layout->sidebar;
        bool folded = layout->sidebarCollapsed;

        auto panel = div(ctx, mk(uiRoot, 1000),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(r.height)})
                .with_absolute_position()
                .with_translate(r.x, r.y)
                .with_custom_background(theme::chrome::sidebar())
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_roundness(0.0f)
                .with_render_layer(app->showSettings && hosts_settings(r.width)
                                       ? 12
                                       : 1)
                .with_debug_name("sidebar"));

        render_header(ctx, panel.ent(), *layout, folded);
        // Children by parent, rebuilt only when the sub-agent catalog's
        // revision moves -- no pass over the main catalog is added.
        childIndex_.sync(app->subagentSessions, app->subagentCatalogRevision);

        render_rail_divider(ctx, uiRoot, *layout);

        if (folded) {
            render_smart_views(ctx, panel.ent(), *app, folded, r.width);
            // Under the shelf, the reference's collapsed column
            // (D122996657..66): search as one more shelf row, the expanded
            // column's rule, then a dot per thread Home lists.
            render_rail_search(ctx, panel.ent(), *layout);
            render_rail_rule(ctx, panel.ent());
            render_rail_dots(ctx, panel.ent(), uiRoot, *app, r);
            // A digest card in the main pane can have opened the menu, so it
            // still gets a chance to draw.
            render_row_menu(ctx, uiRoot, *app);
            return;
        }
        railHover_.close();

        // Unfolded: the measured order — traffic-light gap, VIEWS strip,
        // view rows, rule, then EITHER the settings pane list or the search
        // and the conversations.
        views_header(ctx, panel.ent(), *app, *layout, r.width);
        const bool viewsOpen = app->collapsedFolders.count(kViewsKey) == 0;
        if (viewsOpen) render_smart_views(ctx, panel.ent(), *app, folded, r.width);
        section_rule(ctx, panel.ent());

        // Settings swaps the LOWER HALF of the column and nothing above it.
        // This used to replace the whole sidebar, which took the way out
        // with it: with Settings up there was no Home to click and no view
        // to switch to. The reference is explicit -- "Settings swaps the
        // LOWER half only... the shelf stays put, because it is how you get
        // back" (SidebarColumn) -- and its own capture shows the shelf live
        // beside an open Settings tab, with Settings marked as the current
        // view.
        if (app->showSettings && hosts_settings(r.width)) {
            render_settings_search(ctx, panel.ent(), *app, r.width);
            spacer(ctx, panel.ent(), 9, kSbListGap);
            // The pane list scrolls inside what is left above the footer:
            // eleven panes and four headings outgrow a 760-pt window.
            const float navH = std::max(
                40.0f, r.height - scroll_top_offset(viewsOpen) - kSbFooterH - update_strip_h(*app));
            render_settings_pane_list(ctx, panel.ent(), *app, r.width, false, navH);
            render_footer(ctx, panel.ent(), *app, r);
            render_row_menu(ctx, uiRoot, *app);
            return;
        }

        app->bulkVisibleOrderShown = std::move(app->bulkVisibleOrder);
        app->bulkVisibleOrder.clear();
        if (app->bulk.selecting) render_bulk_bar(ctx, panel.ent(), *app, r.width);
        else render_search(ctx, panel.ent(), *app, r.width);
        // The 4px the list is offset by, as a real child so the column keeps
        // stacking (afterhours has no margin-collapse to lean on).
        spacer(ctx, panel.ent(), 9, kSbListGap);

        // Scrollable region: one flat, activity-ordered session list.
        float used = scroll_top_offset(viewsOpen);
        float scrollH = r.height - used - kSbFooterH - update_strip_h(*app);
        if (scrollH < 40.0f) scrollH = 40.0f;
        auto scroll = div(ctx, mk(panel.ent(), 5),
            preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f), pixels(scrollH)})
                // preset::ScrollPanel is a FlexDirection::Column but leaves
                // flex_wrap at its Wrap default. The sidebar puts MANY direct
                // children in this panel (folder heads + 90+ chat rows); once
                // their stacked height exceeds the viewport, a WRAPPING column
                // wraps the overflow into a SECOND column at x += column-width
                // — i.e. off the right edge of the sidebar, where the scroll
                // viewport's scissor clips it away. The visible result: only
                // the first viewport-height of rows ever draws; every row past
                // content-Y ≈ viewport height renders (and lays out) in a
                // clipped-out second column, so at a non-zero scroll offset the
                // list looks empty even though the rows exist + stay clickable
                // (their hit rects use the same wrapped positions). Forcing
                // NoWrap keeps every child stacked in ONE column so the scroll
                // offset simply slides the whole list. (The main-pane
                // ScrollPanels don't hit this because they hold a SINGLE
                // content child; only this many-direct-children panel wraps.)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::chrome::sidebar())
                .with_debug_name("sidebar_scroll"));
        // Match the OS "natural scrolling" setting (see util/scroll_prefs.h).
        hanabi::apply_scroll_prefs(scroll.ent());
        // Overlay scrollers, the way Puffin's list has them
        // (`.background(OverlayScrollers())` in HomeSessionList): a bar at rest
        // is a permanent 8px stripe down the sidebar's trailing edge, and it
        // paints over the column rule at x=279 while it is there. afterhours
        // has no auto-hide mode, only a `show_scrollbar` bool, so hanabi drives
        // the bool itself — visible while the pointer is in the list, gone the
        // moment it leaves. The list only became long enough for this to matter
        // when the row cap stopped truncating it to less than one viewport.
        if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
            scroll.ent().get<afterhours::ui::HasScrollView>().show_scrollbar =
                ctx.mouse_in_subtree(scroll.ent().id) ||
                ctx.mouse_was_in_subtree(scroll.ent().id);
        }
        // TEMPORARY scroll indicator (afterhours gap upstream a1b9a4b): thin overlay bar
        // computed from the panel's live HasScrollView metrics.
        // (scrollbar now drawn by afterhours)

        // Workspace-backed folders are real navigation, not metadata: render
        // each named group, then the unfiled catch-all. This mirrors Puffin's
        // Space sections and prevents nonempty workspace rows from vanishing.

        // Live search filter: when the query is non-empty, only matching rows
        // render. Track whether ANY row survived so we can show a no-results
        // empty state.
        const std::string q = lower(app->searchQuery);
        int shown = 0;
        // V6: fill the available vertical space instead of a fixed row cap.
        // The scroll viewport is scrollH px tall and each row is kRowHeight px.
        //
        // TWO viewports, not one. A cap of viewportRows-1 made the panel's
        // content shorter than the panel by construction, so the sidebar's
        // ScrollPanel had nothing to scroll: a twenty-session catalog showed
        // eighteen rows and spent the nineteenth slot on a button saying "Show
        // 2 more…", which costs a row to save a row. The reference just keeps
        // going and scrolls — twenty rows, the last one clipped by the footer.
        // Rendering two viewports' worth restores that for any list up to
        // ~38 rows while keeping the guard: rendered rows are still bounded by
        // viewport height and not by list size, which is the only property the
        // cap was ever protecting.
        int viewportRows = static_cast<int>(scrollH / kRowHeight);
        int fillCap = viewportRows * 2;
        if (fillCap < kBucketCap) fillCap = kBucketCap;
        if (app->subagentSidebarOpen) {
            shown +=
                render_subagent_sidebar(ctx, scroll.ent(), *app, q, r.width);
        } else {
            // A saved (user) view filters the list itself: the store's
            // `keeps` decides membership, and the view's id is the cache
            // key so switching views rebuilds. The five built-in views
            // keep their own paths (they are panes, not filters over this
            // list).
            const hanabi::views::SavedView* userView =
                app->savedViewId.empty()
                    ? nullptr
                    : Settings::get().saved_views().find(app->savedViewId);
            if (userView != nullptr && userView->builtIn) userView = nullptr;
            model::SidebarBuckets::KeepFn keep;
            if (userView != nullptr)
                keep = [userView](const api::SessionSummary& s) {
                    return hanabi::views::keeps(*userView, s);
                };
            // The cache key is the view's FILTER RECORD, not its id: an
            // edit to the query, workspace or attention under the same id
            // changes membership and must rebuild the buckets too.
            std::string keepKey;
            if (userView != nullptr) {
                keepKey.reserve(64);
                keepKey += userView->id;
                keepKey += '\x1f';
                keepKey += hanabi::views::scope_name(userView->scope);
                keepKey += '\x1f';
                keepKey += hanabi::views::attention_name(userView->attention);
                keepKey += '\x1f';
                keepKey += userView->workspace;
                keepKey += '\x1f';
                keepKey += userView->query;
            }
            const model::Grouping grouping =
                model::grouping_from(Settings::get().get_session_grouping());
            buckets_.set_grouping(grouping, Settings::get().get_only_ungrouped());
            buckets_.set_show_automation(app->showAutomation);
            buckets_.rebuild(
                app->sessionCatalogRevision, app->sessions, q,
                app->collapsedFolders.count(kHideAutoKey) > 0,
                [](const std::string& id, const std::string& needle) {
                    return api::disk_cache::content_matches(id, needle);
                },
                keep, keepKey);
            app->automationCount = buckets_.automation_count();
            folderNames_ = buckets_.folders();
            // An empty web folder has no member to discover it by, but it is
            // still a place the reader made: list its header too.
            if (grouping == model::Grouping::Folder && q.empty())
                for (const auto& f : app->webFolders.folders) {
                    const std::string key = "folder:" + f.id;
                    if (std::find(folderNames_.begin(), folderNames_.end(), key) ==
                        folderNames_.end())
                        folderNames_.push_back(key);
                }
            // Space sections first, in the Space list's own order (pinned,
            // then Metamate's rank, then name); then workspace folders by
            // name.
            const auto spaceRank = [app](const std::string& key) -> int {
                if (model::is_web_folder_section(key)) {
                    // Web folders in the web app's own order.
                    const std::string id = key.substr(7);
                    for (std::size_t i = 0; i < app->webFolders.folders.size(); ++i)
                        if (app->webFolders.folders[i].id == id) return static_cast<int>(i);
                    return static_cast<int>(app->webFolders.folders.size());
                }
                if (!model::is_space_section(key)) return -1;
                const std::string id = key.substr(6);
                for (std::size_t i = 0; i < app->spaces.size(); ++i)
                    if (app->spaces[i].id == id) return static_cast<int>(i);
                return static_cast<int>(app->spaces.size());
            };
            const auto noNode = [](const std::string& key) { return key == "node:"; };
            std::sort(folderNames_.begin(), folderNames_.end(),
                      [&](const std::string& a, const std::string& b) {
                          if (noNode(a) != noNode(b)) return noNode(b);
                          const int ra = spaceRank(a), rb = spaceRank(b);
                          if ((ra >= 0) != (rb >= 0)) return ra >= 0;
                          if (ra >= 0 && ra != rb) return ra < rb;
                          const std::string an = section_display_name(*app, a);
                          const std::string bn = section_display_name(*app, b);
                          return an == bn ? a < b : an < bn;
                      });
            if (!app->foldersDefaultCollapsedSeeded && !folderNames_.empty()) {
                for (const auto& folder : folderNames_)
                    app->collapsedFolders.insert(folder);
                app->foldersDefaultCollapsedSeeded = true;
            }
            for (const auto& folder : folderNames_) {
                shown += render_folder(
                    ctx, scroll.ent(), folder_base(folder),
                    section_display_name(*app, folder), folder,
                    buckets_.members(folder), *app, q, r.width,
                    /*archivedStyle=*/false, /*catchAll=*/false,
                    /*headerless=*/false);
            }
            // PINNED then RECENTS, each with its own header and count --
            // the reference's arrangement (SidebarSection over the list,
            // "PINNED (7)", "RECENTS (32)"). hanabi drew one unheaded run
            // of everything, so a pinned thread was findable only by its
            // star. The two lists come out of the same catch-all bucket, so
            // the ordering, the cap and the search behaviour are unchanged;
            // only which of the two a session falls into is new.
            pinnedMembers_.clear();
            recentMembers_.clear();
            // Flat: one list, no Pinned carve (pins still sort first).
            for (const auto* s : buckets_.recent())
                (s->starred && grouping != model::Grouping::Flat ? pinnedMembers_
                                                                  : recentMembers_)
                    .push_back(s);
            if (!pinnedMembers_.empty())
                shown += render_folder(ctx, scroll.ent(), 880000, "Pinned",
                                       "pinned", pinnedMembers_, *app, q,
                                       r.width, /*archivedStyle=*/false,
                                       /*catchAll=*/true,
                                       /*headerless=*/false,
                                       /*cap=*/fillCap);
            shown += render_folder(ctx, scroll.ent(), 900000,
                                   grouping == model::Grouping::Flat ? "Threads" : "Recents",
                                   "recent", recentMembers_, *app, q, r.width,
                                   /*archivedStyle=*/false,
                                   /*catchAll=*/true, /*headerless=*/false,
                                   /*cap=*/fillCap);
        }

// (Archived is a smart VIEW in the Views section above, not a list
        // section. Sending a message to an archived thread unarchives it,
        // same as the backend behavior.)

        // Test-only (HANABI_SNIPPET_AUDIT=1): the bands the previous frame's
        // snippets actually painted. A script can read a label and never a
        // band, so without this "the matched words are lit" is a claim no test
        // can hold — and this number sitting next to find's own audit is what
        // shows the two counts are separate (find_counts_only_what_it_could
        // _paint.e2e is the rule those bands must not disturb). Absolutely
        // positioned so the test build's extra label cannot push the sidebar's
        // column past its own height, which is a layout warning every frame
        // (gap #53) and a different render than the one being tested.
        const int snippetBands = hanabi::snippet_highlight::take_band_count();
        if (hanabi::test_hooks::snippet_audit())
            div(ctx, mk(panel.ent(), 7),
                ComponentConfig{}
                    .with_label("snippet bands " + std::to_string(snippetBands))
                    .with_size(ComponentSize{pixels(r.width - 20.0f),
                                             pixels(14)})
                    .with_absolute_position()
                    .with_translate(10.0f, r.height - 18.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_render_layer(2)
                    .with_debug_name("sb_snippet_audit"));

        // Test-only (HANABI_ROW_AUDIT=1): rows RENDERED, out of rows MATCHED,
        // and the index of the FIRST one built.
        // The gap between the first two is virtualization, and it is invisible
        // to a script otherwise -- "the list is capped" is a claim about rows
        // that are not there, and the "Show N more" row that would say so rides
        // below the fold by construction.
        //
        // The third number is what makes a scrolled list assertable. A window
        // that never moves off zero and a window that follows the offset both
        // report the same COUNT, and they differ by whether the sidebar can
        // reach row 300 at all -- so a virtualization test with only the count
        // to look at passes just as happily against a list that has silently
        // stopped scrolling. Absolutely positioned on its own
        // layer for the same reason the snippet audit is: a test build's extra
        // label must not push the sidebar's column past its own height, which
        // is a layout warning every frame (gap #53) and a different render
        // than the one being tested.
        if (hanabi::test_hooks::row_audit())
            div(ctx, mk(panel.ent(), 8),
                ComponentConfig{}
                    .with_label("sidebar rows " + std::to_string(rowsRendered_) +
                                " of " + std::to_string(rowsMatched_) +
                                " @ " + std::to_string(rowsFirst_))
                    .with_size(ComponentSize{pixels(r.width - 20.0f),
                                             pixels(14)})
                    .with_absolute_position()
                    .with_translate(10.0f, r.height - 34.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_render_layer(2)
                    .with_debug_name("sb_row_audit"));

        // Test-only (HANABI_WIDGET_AUDIT=1): widgets that are STALE -- built
        // by a screen the app has left, never retired, and walked by every UI
        // system on every frame since (afterhours_gaps.md upstream 2393fe3). Holding this
        // at zero is what src/ui/widget_epoch.h is for, and no other assertion
        // can see it: a widget that should have been retired is by definition
        // not on screen, and the scripted matcher only reads what rendered.
        // Same placement rules as the two audits above.
        if (hanabi::test_hooks::widget_audit())
            div(ctx, mk(panel.ent(), 9),
                ComponentConfig{}
                    .with_label(
                        "stale widgets " +
                        std::to_string(hanabi::widget_epoch::
                                           unretired_stale_count(
                                               hanabi::widget_epoch::
                                                   grace_frames())) +
                        " of " +
                        std::to_string(
                            afterhours::ui::imm::existing_ui_elements.size()))
                    .with_size(ComponentSize{pixels(r.width - 20.0f),
                                             pixels(14)})
                    .with_absolute_position()
                    .with_translate(10.0f, r.height - 50.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_render_layer(2)
                    .with_debug_name("sb_widget_audit"));

        // No-results empty state (only meaningful with a non-empty query).
        if (!q.empty() && shown == 0 && !app->subagentSidebarOpen) {
            div(ctx, mk(scroll.ent(), 900),
                ComponentConfig{}
                    .with_label("No matches for \"" + app->searchQuery + "\"")
                    .with_size(ComponentSize{percent(1.0f), pixels(28)})
                    .with_padding(Padding{.top = pixels(8), .right = pixels(14),
                                          .bottom = pixels(4),
                                          .left = pixels(14)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::MD)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name("sb_no_results"));
        }

        render_footer(ctx, panel.ent(), *app, r);
        render_drop_line(ctx, uiRoot, *app, r, scrollH);
        render_row_menu(ctx, uiRoot, *app);
    }

  private:
    void rebuild_parent_index(const AppComponent& app) {
        if (!parentIndex_.update(app.sessionCatalogRevision,
                                 app.subagentCatalogRevision, app.sessions,
                                 app.subagentSessions)) {
            hanabi::prof::tick("sidebar.subagent_index_hit");
            return;
        }
        hanabi::prof::tick("sidebar.subagent_index_rebuild");
    }

    const api::SessionSummary* indexed_summary(std::string_view id) const {
        return parentIndex_.find(id);
    }

   int render_subagent_sidebar(UIContext<InputAction>& ctx, Entity& parent,
                               AppComponent& app, const std::string& q,
                               float panelW) {
       if (app.subagentListState == LoadState::Loading) {
           div(ctx, mk(parent, 8700),
               ComponentConfig{}
                   .with_label("Loading sub-agents\xe2\x80\xa6")
                   .with_size(ComponentSize{
                       pixels(panelW - kSbInset - kCountRightPad), pixels(34)})
                   .with_margin(Margin{.left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_secondary())
                   .with_font_size(theme::type::MD)
                   .with_alignment(TextAlignment::Left)
                   .with_debug_name("subagents_loading"));
           return 0;
       }
       if (app.subagentListState == LoadState::Error) {
           div(ctx, mk(parent, 8701),
               ComponentConfig{}
                   .with_label(app.subagentListError)
                   .with_size(ComponentSize{
                       pixels(panelW - kSbInset - kCountRightPad), pixels(44)})
                   .with_margin(Margin{.left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::destructive())
                   .with_font_size(theme::type::SM)
                   .with_alignment(TextAlignment::Left)
                   .with_debug_name("subagents_error"));
           return 0;
       }

       rebuild_parent_index(app);
       subagentMembers_.clear();
       int active = 0;
       int completed = 0;
       int blocked = 0;
       int failed = 0;
       {
       hanabi::prof::Scope collectScope("sidebar.subagent_collect");
       for (const auto& child : app.subagentSessions) {
           const auto* parentSummary =
               q.empty() ? nullptr : indexed_summary(child.parent_id);
           const std::string parentTitle =
               parentSummary == nullptr ? std::string{} : parentSummary->title;
           if (!q.empty() && !model::title_matches(child.title, q) &&
               !model::title_matches(parentTitle, q))
               continue;
           subagentMembers_.push_back(&child);
           if (child.state == api::ThreadState::Running)
               ++active;
           else if (child.tag == api::ThreadTag::Failed)
               ++failed;
           else if (child.tag == api::ThreadTag::Blocked ||
                    child.tag == api::ThreadTag::Waiting)
               ++blocked;
           else
               ++completed;
       }
       }
       // The sub-agent list holds still too (kt-mdk3, the web's 9/20 fix:
       // "sidebar and sub-agent rows active within a minute keep their
       // places"). The catalog arrives newest-activity first, so with many
       // children working the rows fought for the top slot faster than one
       // could be clicked; the main list's hysteresis now holds this one.
       // Re-ordered only when the catalog or the query moved, or a 15 s
       // bucket turned (a hold expires), never per frame: the order is kept
       // and replayed, so an idle frame allocates nothing.
       {
           const std::int64_t now = capture_clock::inbox_now();
           const SubagentOrderKey key{app.subagentCatalogRevision, q, now / 15};
           if (!(key == subagentOrderKey_) || subagentOrdered_.size() != subagentMembers_.size()) {
               subagentOrderKey_ = key;
               hanabi::sidebar_hysteresis::apply(
                   subagentMembers_, hysteresis_[q.empty() ? "__subagents" : "__subagents_q"], now,
                   [](const api::SessionSummary* s) { return s->id; },
                   [](const api::SessionSummary* s) { return s->updated_at; });
               subagentOrdered_ = subagentMembers_;
           } else {
               subagentMembers_ = subagentOrdered_;
           }
       }

       auto head =
           div(ctx, mk(parent, 8710),
               ComponentConfig{}
                   .with_size(ComponentSize{percent(1.0f), pixels(48)})
                   .with_flex_direction(FlexDirection::Column)
                   .with_flex_wrap(FlexWrap::NoWrap)
                   .with_padding(Padding{.top = pixels(5),
                                         .right = pixels(kCountRightPad),
                                         .bottom = pixels(3),
                                         .left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_debug_name("subagents_summary"));
       div(ctx, mk(head.ent(), 1),
           ComponentConfig{}
               .with_label("SUB-AGENTS")
               .with_size(ComponentSize{percent(1.0f), pixels(18)})
               .with_transparent_bg()
               .with_custom_text_color(theme::text_faint())
               .with_font_size(theme::type::MICRO)
               .with_letter_spacing(0.8f)
               .with_alignment(TextAlignment::Left));
       div(ctx, mk(head.ent(), 2),
           ComponentConfig{}
               .with_label("active " + std::to_string(active) +
                           "  \xc2\xb7  completed " +
                           std::to_string(completed) + "  \xc2\xb7  failed " +
                           std::to_string(failed) + "  \xc2\xb7  blocked " +
                           std::to_string(blocked))
               .with_size(ComponentSize{percent(1.0f), pixels(18)})
               .with_transparent_bg()
               .with_custom_text_color(theme::text_secondary())
               .with_font_size(theme::type::SM)
               .with_alignment(TextAlignment::Left)
               .with_debug_name("subagents_counts"));

       const int total = static_cast<int>(subagentMembers_.size());
       hanabi::prof::gauge("sidebar.subagent_matches", total);
       if (total == 0) {
           div(ctx, mk(parent, 8720),
               ComponentConfig{}
                   .with_label(q.empty() ? "No sub-agents"
                                         : "No matching sub-agents")
                   .with_size(ComponentSize{
                       pixels(panelW - kSbInset - kCountRightPad), pixels(32)})
                   .with_margin(Margin{.left = pixels(kSbInset)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_faint())
                   .with_font_size(theme::type::MD)
                   .with_alignment(TextAlignment::Left)
                   .with_debug_name("subagents_empty"));
           rowsRendered_ = rowsMatched_ = rowsFirst_ = 0;
           return 0;
       }

       const RowWindow window = row_window(parent, total, true);
       render_row_spacer(ctx, parent, 8721, window.above);
       for (int i = window.first; i < window.last; ++i) {
           const api::SessionSummary& child = *subagentMembers_[i];
           const auto* parentSummary = indexed_summary(child.parent_id);
           const std::string parentTitle =
               parentSummary == nullptr
                   ? std::string("unknown parent")
                   : fmtutil::ellipsize(parentSummary->title, 26);
           auto row = button(
               ctx, mk(parent, 8730 + i),
               ComponentConfig{}
                   .with_size(ComponentSize{percent(1.0f), pixels(kRowHeight)})
                   .with_flex_direction(FlexDirection::Row)
                   .with_flex_wrap(FlexWrap::NoWrap)
                   .with_align_items(AlignItems::Center)
                   .with_padding(Padding{.right = pixels(kCountRightPad),
                                         .left = pixels(kSbInset)})
                   .with_custom_background(theme::chrome::sidebar())
                   .with_custom_hover_bg(
                       theme::hover_over(theme::chrome::sidebar()))
                   .with_click_activation(ClickActivationMode::Press)
                   .with_roundness(0.0f)
                   .with_debug_name("subagent_row_" + child.id));
           div(ctx, mk(row.ent(), 1),
               ComponentConfig{}
                   .with_label(" ")
                   .with_size(ComponentSize{pixels(16), pixels(24)})
                   .with_transparent_bg()
                   .with_on_draw_fg(
                       [glyph = sidebar_glyph(child),
                        failed = child.tag == api::ThreadTag::Failed,
                        moment = row_moment(child, sidebar_glyph(child),
                                            child.tag == api::ThreadTag::Failed)](RectangleType rect) {
                           draw_mark(rect, glyph, theme::chrome::sidebar(), failed, moment);
                       }));
           auto text =
               div(ctx, mk(row.ent(), 2),
                   ComponentConfig{}
                       .with_size(ComponentSize{
                           pixels(std::max(40.0f, panelW - kSbInset -
                                                      kCountRightPad - 16.0f)),
                           pixels(kRowHeight)})
                       .with_flex_direction(FlexDirection::Column)
                       .with_flex_wrap(FlexWrap::NoWrap)
                       .with_transparent_bg());
           div(ctx, mk(text.ent(), 1),
               ComponentConfig{}
                   .with_label(fmtutil::ellipsize(child.title, 30))
                   .with_size(ComponentSize{percent(1.0f), pixels(17)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_primary())
                   .with_font_size(theme::type::SM)
                   .with_alignment(TextAlignment::Left));
           div(ctx, mk(text.ent(), 2),
               ComponentConfig{}
                   .with_label(parentTitle)
                   .with_size(ComponentSize{percent(1.0f), pixels(13)})
                   .with_transparent_bg()
                   .with_custom_text_color(theme::text_faint())
                   .with_font_size(theme::type::MICRO)
                   .with_alignment(TextAlignment::Left));
           if (row) {
               app.requestOpenTab = child.id;
               app.requestOpenTabPane = app.focusedPane;
               app.requestOpenTabKeep = false;
               app.view = SmartView::Chat;
           }
       }
       render_row_spacer(ctx, parent, 8722, window.below);
       rowsRendered_ = window.last - window.first;
       rowsMatched_ = total;
       rowsFirst_ = window.first;
       return rowsRendered_;
   }

    // ---- drop-zone line (drag-to-reorder) ----
    // One absolutely-positioned hairline for the WHOLE list, drawn only while a
    // drag is live — not a per-row affordance. Its y was computed from the
    // dragged group's rendered band (render_group), so the line the user sees
    // and the slot the drop uses are the same number. Clamped to the scroll
    // viewport so a drag past the last row cannot paint over the chrome.
    void render_drop_line(UIContext<InputAction>& ctx, Entity& uiRoot,
                          AppComponent& app, const LayoutComponent::Rect& r,
                          float scrollH) {
        if (!app.rowDrag.live) return;
        const float top =
            r.y + scroll_top_offset(app.collapsedFolders.count(kViewsKey) == 0);
        float y = std::clamp(app.rowDrag.lineY, top, top + scrollH - 2.0f);
        div(ctx, mk(uiRoot, 8890),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width - kRowLeftInset - 8.0f),
                                         pixels(2)})
                .with_absolute_position()
                .with_translate(r.x + kRowLeftInset, y)
                .with_custom_background(theme::accent())
                .with_roundness(0.0f)
                .with_render_layer(20)
                .with_debug_name("row_drop_line"));
    }

    // ---- right-click menu on a thread row ----
    // Anchored at the cursor, above everything. Rename… is offered only when
    // the backend actually has the verb; Archive and Mute are machine-local,
    // so they are
    // always there.
    // ---- the folded rail below the shelf (kt-9vy8) -------------------------
    // The reference's collapsed sidebar (D122996657..D122996666): under the
    // shelf icons, a search glyph styled as one more shelf row, a hairline,
    // and one dot per thread Home lists (sidebar_rail.h has the arithmetic).

    // The search glyph: the rail has no room for a field, so it opens the
    // sidebar and puts the caret in the search field there.
    void render_rail_search(UIContext<InputAction>& ctx, Entity& parent,
                            LayoutComponent& layout) {
        auto wrap = div(ctx, mk(parent, 61),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(0), .right = pixels(4.0f),
                                      .bottom = pixels(0),
                                      .left = pixels(kRailIconInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("rail_search_wrap"));
        // A shelf row's own box: 30 tall, the same hover wash and corners.
        auto row = div(ctx, mk(wrap.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(30.0f)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(kSvPadTop), .right = pixels(kBadgeRightPad),
                                      .bottom = pixels(4.0f), .left = pixels(0)})
                .with_margin(Margin{.top = pixels(kSvFillTop), .right = pixels(0),
                                    .bottom = pixels(1.0f), .left = pixels(0)})
                .with_custom_background(theme::chrome::sidebar())
                .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.3f)
                .with_debug_name("rail_search"));
        hanabi::a11y::set_name(row.ent(), "Search");
        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(kRailIconSlot), pixels(22)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "search", "", theme::text_faint(), kViewIconPx, -1.0f))
                .with_debug_name("rail_search_icon"));
        if (pointer_click(ctx, row.ent())) {
            layout.sidebarCollapsed = false;
            Settings::get().set_sidebar_collapsed(false);
            focusSearchNext_ = true;
            railHover_.close();
        }
    }

    // The hairline between the search glyph and the dots: the expanded
    // column's rule colour, across the whole rail.
    void render_rail_rule(UIContext<InputAction>& ctx, Entity& parent) {
        div(ctx, mk(parent, 62),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(1.0f)})
                .with_margin(Margin{.top = pixels(4.0f)})
                .with_custom_background(theme::border())
                .with_roundness(0.0f)
                .with_debug_name("rail_rule"));
    }

    // One dot per Home thread, scrolling by whole rows under two arrow slots.
    void render_rail_dots(UIContext<InputAction>& ctx, Entity& parent,
                          Entity& uiRoot, AppComponent& app,
                          const LayoutComponent::Rect& r) {
        // The list, rebuilt only when the catalog or the switch moves.
        const bool hideTitles = app.collapsedFolders.count(kHideAutoKey) > 0;
        if (railRevision_ != app.sessionCatalogRevision ||
            railShowAuto_ != app.showAutomation || railHideTitles_ != hideTitles) {
            railSessions_.clear();
            for (const api::SessionSummary& s : app.sessions)
                if (rail::shows(s, app.showAutomation, hideTitles))
                    railSessions_.push_back(s.id);
            railRevision_ = app.sessionCatalogRevision;
            railShowAuto_ = app.showAutomation;
            railHideTitles_ = hideTitles;
        }
        const std::size_t n = railSessions_.size();

        // The column runs from under the rule to the rail's foot. Its top is
        // last frame's (everything above it is fixed-height); the dots are
        // sized from it rather than by an expanding box, which would grow
        // with the dots it holds.
        const float colH = railColTop_ > 0.0f ? std::max(0.0f, r.y + r.height - railColTop_) : 0.0f;
        auto col = div(ctx, mk(parent, 63),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(colH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("rail_dots_col"));

        if (col.ent().has<afterhours::ui::UIComponent>())
            railColTop_ = col.ent().get<afterhours::ui::UIComponent>().rect().y;
        // The visible column, snapped to whole rows so no dot is ever cut by
        // an edge.
        const float viewH = std::max(0.0f, colH - 2.0f * rail::kArrowSlotH);
        const float visibleH = std::floor(viewH / rail::kRowH) * rail::kRowH;
        railScroll_.visibleH = visibleH;
        railScroll_.contentH = rail::content_h(n);
        // A wheel over the dots moves whole rows.
        const bool overDots = afterhours::ui::is_mouse_inside(ctx.mouse.pos, railViewRect_);
        if (overDots) {
            const auto wheel = afterhours::input::get_mouse_wheel_move_v();
            if (wheel.y != 0.0f) {
                const float rows = wheel.y > 0.0f ? -std::ceil(wheel.y) : std::ceil(-wheel.y);
                railScroll_.top += rows * rail::kRowH;
            }
        }
        railScroll_.top = railScroll_.clamp(std::round(railScroll_.top / rail::kRowH) * rail::kRowH);

        const auto arrow = [&](int key, bool down) {
            const bool shown = down ? railScroll_.hides_below() : railScroll_.hides_above();
            auto slot = div(ctx, mk(col.ent(), key),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(rail::kArrowSlotH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name(down ? "rail_arrow_slot_down" : "rail_arrow_slot_up"));
            if (!shown) return;
            auto btn = div(ctx, mk(slot.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{percent(1.0f), pixels(rail::kArrowSlotH)})
                    .with_transparent_bg()
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_roundness(0.0f)
                    .with_on_draw_fg([down](RectangleType rc) {
                        const float cx = rc.x + rc.width * 0.5f;
                        const float cy = rc.y + rc.height * 0.5f;
                        const float hw = rail::kArrowGlyphPx * 0.5f;
                        const float hh = rail::kArrowGlyphPx * 0.25f;
                        const float dy = down ? hh : -hh;
                        const theme::Color c = theme::text_secondary();
                        afterhours::draw_line_ex(afterhours::vec2{cx - hw, cy - dy},
                                                 afterhours::vec2{cx, cy + dy}, 1.6f, c);
                        afterhours::draw_line_ex(afterhours::vec2{cx, cy + dy},
                                                 afterhours::vec2{cx + hw, cy - dy}, 1.6f, c);
                    })
                    .with_debug_name(down ? "rail_arrow_down" : "rail_arrow_up"));
            hanabi::a11y::set_name(btn.ent(), down ? "Scroll down" : "Scroll up");
            btn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            if (pointer_click(ctx, btn.ent()))
                railScroll_.top = railScroll_.page_target(down);
        };

        arrow(1, false);
        auto view = div(ctx, mk(col.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(viewH)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("rail_dots"));
        arrow(3, true);
        if (view.ent().has<afterhours::ui::UIComponent>()) {
            const RectangleType vr = view.ent().get<afterhours::ui::UIComponent>().rect();
            railViewRect_ = vr;
        }

        const std::size_t first = static_cast<std::size_t>(railScroll_.top / rail::kRowH);
        const std::size_t cap = static_cast<std::size_t>(visibleH / rail::kRowH);
        const std::size_t last = std::min(n, first + cap);
        std::string under;
        for (std::size_t i = first; i < last; ++i) {
            const api::SessionSummary* s = app.find_summary(railSessions_[i]);
            if (s == nullptr) continue;
            const theme::Color tint = mark_color(sidebar_glyph(*s));
            auto dot = div(ctx, mk(view.ent(), static_cast<afterhours::EntityID>(i)),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{percent(1.0f), pixels(rail::kRowH)})
                    .with_transparent_bg()
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_roundness(0.0f)
                    .with_on_draw_fg([tint](RectangleType rc) {
                        afterhours::draw_circle_v(
                            afterhours::vec2{rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f},
                            rail::kDotDiameter * 0.5f, tint);
                    })
                    .with_debug_name("rail_dot_" + std::to_string(i - first)));
            hanabi::a11y::set_name(dot.ent(), s->title.empty() ? s->id : s->title);
            dot.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            if (dot.ent().has<afterhours::ui::UIComponent>()) {
                const RectangleType dr = dot.ent().get<afterhours::ui::UIComponent>().rect();
                if (dr.width > 0.0f && afterhours::ui::is_mouse_inside(ctx.mouse.pos, dr))
                    under = s->id;
            }
            if (pointer_click(ctx, dot.ent())) {
                railHover_.close();
                app.requestOpenTab = s->id;
                app.requestOpenTabPane = app.focusedPane;
                app.requestOpenTabKeep = false;
                app.view = SmartView::Chat;
            }
        }
        railHover_.step(under, railClock_);
        render_rail_card(ctx, uiRoot, app, r);
    }

    // The card a dot opens: the thread's name and the last message you sent
    // it, beside the rail with its arrow on the dot.
    void render_rail_card(UIContext<InputAction>& ctx, Entity& uiRoot,
                          AppComponent& app, const LayoutComponent::Rect& r) {
        const std::string& id = railHover_.shown;
        if (id.empty()) return;
        const api::SessionSummary* s = app.find_summary(id);
        if (s == nullptr) return;
        // A card never points at a dot scrolled out of view.
        std::size_t index = railSessions_.size();
        for (std::size_t i = 0; i < railSessions_.size(); ++i)
            if (railSessions_[i] == id) index = i;
        if (index == railSessions_.size() || !rail::row_visible(railScroll_, index)) return;

        const std::string message = rail_peek_line(app, *s);
        const std::string title = s->title.empty() ? std::string("Untitled") : s->title;
        const float textW = rail::kCardW - 2.0f * rail::kCardPad - rail::kCardArrowDepth;
        const float titlePx = theme::type::CHROME_BODY;
        const float msgPx = theme::type::SM;
        const float titleLineH = std::round(titlePx * 1.35f);
        const float msgLineH = std::round(msgPx * 1.4f);
        const auto lines_of = [&](const std::string& text, float px, int cap) {
            std::vector<std::string> ls = afterhours::ui::wrap_text(
                text, textW - 2.0f * afterhours::ui::kTextInset,
                afterhours::ui::UIComponent::DEFAULT_FONT, px);
            if (ls.empty()) ls.push_back(text);
            if (static_cast<int>(ls.size()) > cap) {
                ls.resize(static_cast<std::size_t>(cap));
                ls.back() += "\xe2\x80\xa6";
            }
            return ls;
        };
        const std::vector<std::string> titleLines = lines_of(title, titlePx, rail::kCardTitleLines);
        const std::vector<std::string> msgLines = lines_of(message, msgPx, rail::kCardMessageLines);
        const float cardH = 2.0f * rail::kCardPad +
                            static_cast<float>(titleLines.size()) * titleLineH + 4.0f +
                            static_cast<float>(msgLines.size()) * msgLineH;
        // Fixed-height rows, so a dot's centre is arithmetic.
        const float dotY = railViewRect_.y + rail::dot_center(index) - railScroll_.top;
        const auto place = rail::card_placement(dotY, cardH, r.y, r.height);
        const float arrowY = rail::arrow_tip(place.arrowY, cardH);

        auto card = div(ctx, mk(uiRoot, 8896),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(rail::kCardW), pixels(cardH)})
                .with_absolute_position()
                .with_translate(r.x + r.width + rail::kCardGap, place.top)
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(rail::kCardPad), .right = pixels(rail::kCardPad),
                                      .bottom = pixels(rail::kCardPad),
                                      .left = pixels(rail::kCardPad + rail::kCardArrowDepth)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(20)
                .with_on_draw_bg([arrowY](RectangleType rc) {
                    // The body, then the arrow on its leading edge pointing
                    // at the dot: each drawn twice, hairline colour then the
                    // fill 1px inside it, so the two read as one outlined
                    // shape (filled triangles, not stroked lines, which do
                    // not survive a 1px diagonal at 1x).
                    const float left = rc.x + rail::kCardArrowDepth;
                    const RectangleType body{left, rc.y, rc.width - rail::kCardArrowDepth, rc.height};
                    const float rad = rail::kCardCorner / (std::min(body.width, body.height) * 0.5f);
                    const theme::Color line = theme::border();
                    const theme::Color fill = theme::chrome::raised();
                    afterhours::draw_rectangle_rounded(body, rad, 6, line);
                    const RectangleType inner{body.x + 1.0f, body.y + 1.0f, body.width - 2.0f,
                                              body.height - 2.0f};
                    afterhours::draw_rectangle_rounded(inner, rad, 6, fill);
                    const float half = rail::kCardArrowW * 0.5f;
                    const float tip = rc.y + arrowY;
                    afterhours::draw_triangle(afterhours::vec2{left + 1.0f, tip - half - 1.0f},
                                              afterhours::vec2{rc.x - 1.0f, tip},
                                              afterhours::vec2{left + 1.0f, tip + half + 1.0f}, line);
                    afterhours::draw_triangle(afterhours::vec2{left + 1.5f, tip - half},
                                              afterhours::vec2{rc.x + 0.5f, tip},
                                              afterhours::vec2{left + 1.5f, tip + half}, fill);
                })
                .with_debug_name("rail_card"));
        int key = 1;
        for (std::size_t i = 0; i < titleLines.size(); ++i)
            div(ctx, mk(card.ent(), key++),
                ComponentConfig{}
                    .with_label(titleLines[i])
                    .with_size(ComponentSize{pixels(textW), pixels(titleLineH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(titlePx)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("rail_card_title"));
        div(ctx, mk(card.ent(), key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(textW), pixels(4.0f)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("rail_card_gap"));
        for (std::size_t i = 0; i < msgLines.size(); ++i)
            div(ctx, mk(card.ent(), key++),
                ComponentConfig{}
                    .with_label(msgLines[i])
                    .with_size(ComponentSize{pixels(textW), pixels(msgLineH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(msgPx)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("rail_card_message"));
    }

    // The card's second line. The reference reads the session's events
    // newest-first from the server (D122996655/6); Hanabi has no such read
    // that leaves a dormant session asleep (get_session attaches a
    // subscription), so this quotes what the client already holds: the
    // transcript open in a pane, else the one cached on disk -- read on a
    // worker, once per thread and catalog stamp.
    std::string rail_peek_line(AppComponent& app, const api::SessionSummary& s) {
        if (railPeekId_ != s.id || railPeekStamp_ != s.updated_at) {
            railPeekId_ = s.id;
            railPeekStamp_ = s.updated_at;
            railPeekState_ = PeekState::Loading;
            railPeekText_.clear();
            railPeekWanted_ = true;
        }
        for (const Pane& p : app.panes)
            if (p.openSession && p.openSession->summary.id == s.id) {
                railPeekText_ = rail::last_sent(p.openSession->messages);
                railPeekState_ = railPeekText_.empty() ? PeekState::None : PeekState::Found;
                railPeekWanted_ = false;
            }
        if (railPeekFuture_.valid() &&
            railPeekFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            std::optional<api::Session> got = railPeekFuture_.get();
            if (railPeekFutureId_ == railPeekId_ && railPeekState_ == PeekState::Loading) {
                railPeekText_ = got ? rail::last_sent(got->messages) : std::string();
                railPeekState_ = railPeekText_.empty() ? PeekState::None : PeekState::Found;
                railPeekWanted_ = false;
            }
        }
        if (railPeekWanted_ && !railPeekFuture_.valid()) {
            railPeekWanted_ = false;
            if (rail_disk_cache_on(app)) {
                const std::string id = s.id;
                railPeekFutureId_ = id;
                railPeekFuture_ = std::async(std::launch::async, [id] {
                    return api::disk_cache::load_transcript(id);
                });
            } else {
                railPeekState_ = PeekState::None;
            }
        }
        switch (railPeekState_) {
            case PeekState::Loading: return "Loading\xe2\x80\xa6";
            case PeekState::Found: return railPeekText_;
            case PeekState::None: break;
        }
        return "No recent message from you";
    }
    // The loader's rule (LoaderSystem::disk_cache_enabled): the mock backend
    // keeps no disk cache unless a fixture asks for one.
    static bool rail_disk_cache_on(const AppComponent& app) {
        static const bool mockDisk = [] {
            const char* v = std::getenv("HANABI_MOCK_DISK_CACHE");
            return v != nullptr && *v == '1';
        }();
        return app.backend_label != "mock" || mockDisk;
    }

    void render_row_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                         AppComponent& app) {
        if (!app.rowMenuOpen) return;
        // A new OPENING (a different target than the one the native state
        // was built for) resets the native arm, whichever site set
        // rowMenuOpen -- the sidebar row, the home card, the view shelf.
        {
            const std::string want = !app.rowMenuViewId.empty()
                                         ? "view:" + app.rowMenuViewId
                                         : "session:" + app.rowMenuSessionId;
            if (app.rowMenuNativeScope != want) {
                if (app.nativeRowMenu.open())
                    hanabi::native_menu::cancel(app.nativeRowMenu.generation);
                app.nativeRowMenu.clear();
                app.rowMenuNativeTried = false;
                app.rowMenuNativeScope = want;
            }
        }
        if (app.rowMenuViewId.rfind(kFolderMenuPrefix, 0) == 0) {
            render_folder_menu(ctx, uiRoot, app);
            return;
        }
        if (app.rowMenuViewId == kListMenuId) {
            render_list_menu(ctx, uiRoot, app);
            return;
        }
        if (app.rowMenuViewId == kBulkMoveMenuId) {
            render_bulk_move_menu(ctx, uiRoot, app);
            return;
        }
        if (app.rowMenuViewId.rfind(kSpaceMenuPrefix, 0) == 0) {
            render_space_menu(ctx, uiRoot, app);
            return;
        }
        if (!app.rowMenuViewId.empty()) {
            render_view_menu(ctx, uiRoot, app);
            return;
        }
        const api::SessionSummary* target = app.find_summary(app.rowMenuSessionId);
        if (target == nullptr) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, -1);
            app.close_row_menu();
            return;
        }

        enum class Action {
            Open,
            OpenPinned,
            OpenSplit,
            Rename,
            Fork,
            Copy,
            Share,
            Pin,
            ExportClipboard,
            OpenWeb,
            Archive,
            Sound,
            Theme,
            Snooze,
            ResetOrder,
            Halt,
            HaltSubtree,
            Resume,
            MoveSpace,
            MoveFolder,
            Divider,  // a group hairline; never activates
        };
        std::vector<Action> actions;
        std::vector<hanabi::surface::MenuItem> items;
        std::string haltSubtreeLabel;
        // Every row carries a stable action_id: the native menu's pick lands a
        // frame or more after this list was built, and is resolved against
        // the SNAPSHOT the menu opened with, by id -- never by index into
        // this frame's vector. A toggle's id names its DIRECTION ("archive" /
        // "unarchive"), so a pick made under the old state is refused if the
        // state changed underneath rather than inverting the new one.
        const auto add = [&](const char* label, const char* name, Action a,
                             const char* actionId, bool disabled = false,
                             bool destructive = false) {
            hanabi::surface::MenuItem m{label, name, destructive, disabled};
            m.action_id = actionId;
            items.push_back(std::move(m));
            actions.push_back(a);
        };
        const auto divider = [&](const char* name) {
            items.push_back(hanabi::surface::MenuItem::divider(name));
            actions.push_back(Action::Divider);
        };
        const bool alreadyOpen = [&] {
            const auto* strip = find_singleton<TabStripComponent>();
            return strip != nullptr && model::session_is_open(*strip, target->id);
        }();
        add("Open", "row_menu_open", Action::Open, "open");
        add("Open & Pin", "row_menu_open_pin", Action::OpenPinned, "open_pin");
        divider("row_menu_divider_open");
        add("Open in Split", "row_menu_open_split", Action::OpenSplit, "open_split", alreadyOpen);
        divider("row_menu_divider_split");
        add("Rename\xe2\x80\xa6", "row_menu_rename", Action::Rename, "rename",
            !(app.client && app.client->supports_rename()));
        add("Fork Session", "row_menu_fork", Action::Fork, "fork",
            !(app.client && app.client->supports_fork()));
        divider("row_menu_divider_rename");
        const bool webBase = model::has_web_base(app.webBaseUrl);
        {
            hanabi::surface::MenuItem m{"Copy", "row_menu_copy", false, false};
            m.action_id = "copy";
            const auto leaf = [&](const char* label, const char* dbg, const char* id, bool off) {
                hanabi::surface::MenuLeaf l;
                l.label = label;
                l.debug_name = dbg;
                l.action_id = id;
                l.disabled = off;
                m.children.push_back(std::move(l));
            };
            leaf("Copy Title", "row_menu_copy_title", "copy_title", target->title.empty());
            leaf("Copy Weblink", "row_menu_copy_weblink", "copy_weblink", !webBase);
            leaf("Copy Deeplink", "row_menu_copy_deeplink", "copy_deeplink", false);
            leaf("Copy Session ID", "row_menu_copy_id", "copy_id", false);
            items.push_back(std::move(m));
            actions.push_back(Action::Copy);
        }
        add("Share\xe2\x80\xa6", "row_menu_share", Action::Share, "share");
        add("Open in Web", "row_menu_open_web", Action::OpenWeb, "open_web", !webBase);
        divider("row_menu_divider_copy");
        add("Export to Clipboard", "row_menu_export_clipboard", Action::ExportClipboard,
            "export_clipboard", app.session_with_messages(target->id) == nullptr);
        divider("row_menu_divider_export");
        if (const api::Session* attached = app.session_with_messages(target->id);
            attached != nullptr && app.client && app.client->supports_halt()) {
            const auto observed = hanabi::halt::Observation::from_state(
                target->id, attached->halted, attached->halted_by, attached->halted_reason);
            const auto rows = hanabi::halt::rows_for(
                observed, api::session_may_halt(*attached), attached->sub_agents.size());
            const bool busy = app.halt_in_flight_for(target->id);
            if (rows.resume) add("Resume", "row_menu_resume", Action::Resume, "resume", busy);
            if (rows.halt) add("Halt", "row_menu_halt", Action::Halt, "halt", busy);
            if (rows.halt_subtree) {
                const std::size_t n = attached->sub_agents.size();
                haltSubtreeLabel = n == 1 ? std::string("Halt with 1 Sub-agent")
                                          : "Halt with " + std::to_string(n) + " Sub-agents";
                add(haltSubtreeLabel.c_str(), "row_menu_halt_subtree", Action::HaltSubtree,
                    "halt_subtree", busy);
            }
            if (rows.any()) divider("row_menu_divider_halt");
        }
        add(target->starred ? "Unpin" : "Pin", "row_menu_pin", Action::Pin,
            target->starred ? "unpin" : "pin");
        {
            const int soundNow = Settings::get().get_sound_override(target->id);
            hanabi::surface::MenuItem m{"Notifications", "row_menu_notifications", false, false};
            m.action_id = "notifications";
            const auto leaf = [&](const char* label, const char* dbg, const char* id, bool off) {
                hanabi::surface::MenuLeaf l;
                l.label = label;
                l.debug_name = dbg;
                l.action_id = id;
                l.disabled = off;
                m.children.push_back(std::move(l));
            };
            leaf(target->muted ? "Unmute" : "Mute", "row_menu_mute",
                 target->muted ? "unmute" : "mute", false);
            m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_sound_divider"));
            for (const hanabi::session_sound::Tone t : hanabi::session_sound::kMenuOrder) {
                hanabi::surface::MenuLeaf l;
                l.label = hanabi::session_sound::menu_label(t, Settings::get().get_notification_sound());
                l.debug_name = hanabi::session_sound::debug_name(t);
                l.action_id = hanabi::session_sound::action_id(t);
                l.disabled = hanabi::session_sound::to_int(t) == soundNow;
                m.children.push_back(std::move(l));
            }
            items.push_back(std::move(m));
            actions.push_back(Action::Sound);
        }
        {
            const hanabi::session_theme::Choice now =
                hanabi::session_theme::parse(Settings::get().get_session_theme(target->id));
            hanabi::surface::MenuItem m{"Theme", "row_menu_theme", false, false};
            m.action_id = "theme";
            const auto leaf = [&](const std::string& label, const std::string& dbg, const std::string& key,
                                  bool off) {
                hanabi::surface::MenuLeaf l;
                l.label = label;
                l.debug_name = dbg;
                l.action_id = hanabi::session_theme::action_id(key);
                l.disabled = off;
                m.children.push_back(std::move(l));
            };
            leaf("Default", "row_menu_theme_inherit", "inherit", now.inherits());
            leaf("Light", "row_menu_theme_light", "light", now.mode == "light");
            leaf("Dark", "row_menu_theme_dark", "dark", now.mode == "dark");
            m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_theme_divider"));
            leaf("App accent", "row_menu_theme_accent_inherit", "accent-inherit", now.accent.empty());
            for (const theme::Swatch& s : theme::kAccentSwatches)
                leaf(s.label, std::string("row_menu_theme_") + s.key, s.key, now.accent == s.key);
            items.push_back(std::move(m));
            actions.push_back(Action::Theme);
        }
        if (app.client && app.client->supports_inbox_state()) {
            const auto snoozed = app.snooze_of(target->id);
            const std::int64_t inboxNow = capture_clock::inbox_now();
            const auto rowDue = hanabi::snooze_menu::due_at(
                snoozed ? std::optional<std::int64_t>(snoozed->snoozed_until) : std::nullopt,
                snoozed ? snoozed->snoozed_at : std::nullopt, inboxNow,
                {target->last_event_unix_ms, target->last_run_complete_unix_ms});
            items.push_back(hanabi::snooze_menu::to_menu_item<hanabi::surface::MenuItem, hanabi::surface::MenuLeaf>(hanabi::snooze_menu::item(
                rowDue, inboxNow, "row_menu_snooze",
                !app.snooze_available() || app.snooze_busy(target->id),
                hanabi::native_snooze_prompt::available())));
            actions.push_back(Action::Snooze);
        }
        // Move to Space (the reference's refile): a submenu of the viewer's
        // Spaces, and out of every Space when the thread is in one.
        if (app.client && app.client->supports_refile() && !app.spaces.empty()) {
            hanabi::surface::MenuItem m{"Move to Space", "row_menu_move_space", false,
                                        !app.refiles.empty()};
            m.action_id = "move_space";
            const std::string current = target->space_group.rfind("space:", 0) == 0
                                            ? target->space_group.substr(6)
                                            : std::string();
            int k = 0;
            for (const auto& sp : app.spaces) {
                hanabi::surface::MenuLeaf leaf;
                leaf.label = sp.name.empty() ? std::string("Space") : sp.name;
                leaf.debug_name = "row_menu_move_space_" + std::to_string(k++);
                leaf.action_id = "space:" + sp.id;
                leaf.disabled = sp.id == current;
                m.children.push_back(std::move(leaf));
            }
            if (!current.empty()) {
                m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_move_space_div"));
                hanabi::surface::MenuLeaf out;
                out.label = "Out of its Space";
                out.debug_name = "row_menu_move_space_out";
                out.action_id = "space:none";
                m.children.push_back(std::move(out));
            }
            items.push_back(std::move(m));
            actions.push_back(Action::MoveSpace);
        }
        // Move to Folder: the viewer's web-app folders, a new one, and out of
        // its folder when it is in one.
        if (app.client && app.client->supports_web_routes()) {
            hanabi::surface::MenuItem m{"Move to Folder", "row_menu_move_folder", false, false};
            m.action_id = "move_folder";
            const std::string current = target->web_folder.rfind("folder:", 0) == 0
                                            ? target->web_folder.substr(7)
                                            : std::string();
            int k = 0;
            for (const auto& f : app.webFolders.folders) {
                hanabi::surface::MenuLeaf leaf;
                leaf.label = f.name;
                leaf.debug_name = "row_menu_move_folder_" + std::to_string(k++);
                leaf.action_id = "folder:" + f.id;
                leaf.disabled = f.id == current;
                m.children.push_back(std::move(leaf));
            }
            if (!app.webFolders.folders.empty())
                m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_move_folder_div"));
            hanabi::surface::MenuLeaf made;
            made.label = "New Folder\xe2\x80\xa6";
            made.debug_name = "row_menu_move_folder_new";
            made.action_id = "folder:new";
            m.children.push_back(std::move(made));
            if (!current.empty()) {
                hanabi::surface::MenuLeaf out;
                out.label = "Out of its Folder";
                out.debug_name = "row_menu_move_folder_out";
                out.action_id = "folder:none";
                m.children.push_back(std::move(out));
            }
            items.push_back(std::move(m));
            actions.push_back(Action::MoveFolder);
        }
        divider("row_menu_divider_mute");
        const bool archivedNow = model::is_archived(*target);
        add(archivedNow ? "Unarchive" : "Archive", "row_menu_archive", Action::Archive,
            archivedNow ? "unarchive" : "archive");
        const std::string orderKey = group_key_for(*target);
        if (app.rowOrder.count(orderKey) != 0) {
            divider("row_menu_divider_archive");
            add("Reset Order", "row_menu_reset_order", Action::ResetOrder, "reset_order");
        }

        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        const std::string targetId = target->id;
        const std::string scope = "session:" + targetId;
        const char* subOverlay = std::getenv("HANABI_TEST_SUBMENU");

        // The native arm: on the frame the menu opens, hand it to AppKit and
        // keep only the snapshot; on later frames read AppKit's answer. When
        // the native arm is unavailable (headless, another platform, a
        // window we do not own) the drawn menu below is the menu, as before.
        hanabi::surface::MenuResult result;
        std::string pickedAction;  // the pick, as an id
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "row_menu", items,
                                              app.rowMenuX, app.rowMenuY,
                                              static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            // AppKit owns the keyboard while it tracks: the Escape / arrows /
            // Return a person presses are the menu's. sokol still sees the
            // key events and the intent systems turn them into
            // CloseContextMenu / arrow / activate for the DRAWN menu -- which
            // is not drawn. Left standing, Escape's intent closed this menu
            // state under AppKit and Return's activated the drawn arm's row.
            // Drained and discarded here, every frame, as the drawn arm's
            // take_menu_keys would have consumed them.
            (void)menu_keys_for(app);
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8890, "row_menu",
                                                        app.nativeRowMenu, scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = app.nativeRowMenu.action_of(result.activated, result.activated_child);
        } else {
            result = hanabi::surface::context_menu(
                ctx, uiRoot, 8890, metrics, app.rowMenuX, app.rowMenuY,
                "CONVERSATION", "row_menu", items, app.menuCursor,
                menu_keys_for(app), hanabi::surface::kContextMenuLayer,
                subOverlay != nullptr ? std::string_view(subOverlay)
                                      : std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = result.activated_action.empty() ? items[result.activated].action_id
                                                               : result.activated_action;
        }

        if (result.activated != hanabi::surface::kNoMenuRow) {
            // Resolve the pick by its ID against THIS frame's items: the row
            // index belonged to the snapshot; the action belongs to the id. A
            // toggle whose direction no longer matches the target's state is
            // absent from this frame's items and so is refused, not inverted.
            std::size_t row = hanabi::surface::kNoMenuRow;
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (pickedAction.empty()) break;
                if (items[i].action_id == pickedAction) row = i;
                for (const hanabi::surface::MenuLeaf& leaf : items[i].children)
                    if (!leaf.disabled && leaf.action_id == pickedAction) row = i;
            }
            if (row == hanabi::surface::kNoMenuRow || items[row].disabled) {
                if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
                return;
            }
            switch (actions[row]) {
                case Action::Open:
                    app.requestOpenTab = targetId;
                    app.requestOpenTabPane = app.focusedPane;
                    app.requestOpenTabKeep = false;
                    break;
                case Action::OpenPinned:
                    app.requestOpenTab = targetId;
                    app.requestOpenTabPane = app.focusedPane;
                    app.requestOpenTabKeep = true;
                    app.requestOpenTabPin = true;
                    break;
                case Action::OpenSplit:
                    app.requestSplitOpen = targetId;
                    break;
                case Action::Rename:
                    app.renameOpen = true;
                    app.renameSessionId = targetId;
                    app.renameDraft = target->title;
                    app.renameError.clear();
                    app.renameSubmit = false;
                    break;
                case Action::Fork:
                    if (!app.forkPending && app.requestForkSourceId.empty()) {
                        app.requestForkSourceId = targetId;
                        app.requestForkMessage.reset();
                        app.requestForkTitle.clear();
                        app.requestForkPane = app.focusedPane;
                    }
                    break;
                case Action::Copy:
                    if (pickedAction == "copy_title") {
                        hanabi::clipboard::set_text(target->title);
                    } else if (pickedAction == "copy_weblink") {
                        if (const std::string url = model::web_url_for(app.webBaseUrl, targetId);
                            !url.empty())
                            hanabi::clipboard::set_text(url);
                    } else if (pickedAction == "copy_deeplink") {
                        hanabi::clipboard::set_text(model::deep_link_for(targetId));
                    } else if (pickedAction == "copy_id") {
                        hanabi::clipboard::set_text(targetId);
                    }
                    break;
                case Action::Share: {
                    const api::SessionSummary* s = app.find_summary(targetId);
                    const auto payload = hanabi::share::session_link(
                        s ? s->title : std::string(), model::web_url_for(app.webBaseUrl, targetId),
                        model::deep_link_for(targetId));
                    hanabi::clipboard::set_text(payload.text);
                    hanabi::test_hooks::record_clipboard_text(payload.text);
                    app.raise_toast(payload.notice, std::string(), AppComponent::ToastUndo::None);
                    break;
                }
                case Action::OpenWeb:
                    if (const std::string url = model::web_url_for(app.webBaseUrl, targetId);
                        !url.empty())
                        hanabi::links::open(url);
                    break;
                case Action::Archive:
                    app.requestToggleArchive = targetId;
                    break;
                case Action::Pin:
                    app.requestToggleStar = targetId;
                    break;
                case Action::ExportClipboard:
                    if (const auto payload = hanabi::transcript_copy::export_clipboard_payload(
                            app.session_with_messages(targetId),
                            app.find_summary(targetId) ? app.find_summary(targetId)->title
                                                       : std::string_view{},
                            targetId))
                        hanabi::clipboard::set_text(*payload);
                    break;
                case Action::Theme:
                    if (const auto key = hanabi::session_theme::picked_key(pickedAction)) {
                        const hanabi::session_theme::Choice next = hanabi::session_theme::apply_pick(
                            hanabi::session_theme::parse(Settings::get().get_session_theme(targetId)), *key);
                        Settings::get().set_session_theme(targetId, hanabi::session_theme::serialize(next));
                    }
                    break;
                case Action::Sound:
                    if (pickedAction == "mute" || pickedAction == "unmute") {
                        app.requestToggleMute = targetId;
                    } else if (pickedAction.rfind("sound:", 0) == 0) {
                        if (const auto t = hanabi::session_sound::parse(pickedAction.substr(6))) {
                            Settings::get().set_sound_override(targetId, hanabi::session_sound::to_int(*t));
                            app.requestTonePreview = hanabi::session_sound::to_int(*t);
                        }
                    }
                    break;
                case Action::Snooze:
                    if (pickedAction == hanabi::snooze_menu::kCustomId) {
                        app.requestSnoozeCustom = targetId;
                    } else if (const auto pick = hanabi::snooze_menu::parse(pickedAction)) {
                        hanabi::inbox_sync::SnoozeRequest req;
                        req.session_id = targetId;
                        req.until = pick->until;
                        app.inbox.request = req;
                    }
                    break;
                case Action::ResetOrder:
                    app.requestResetRowOrder = orderKey;
                    break;
                case Action::MoveFolder:
                    if (pickedAction == "folder:new") {
                        app.renameOpen = true;
                        app.renameSessionId = std::string(model::kNewFolderPrefix) + targetId;
                        app.renameDraft.clear();
                        app.renameError.clear();
                    } else if (pickedAction.rfind("folder:", 0) == 0) {
                        const std::string fid = pickedAction.substr(7);
                        AppComponent::WebFolderOp op;
                        op.kind = AppComponent::WebFolderOp::Kind::File;
                        op.session = targetId;
                        op.id = fid == "none" ? std::string() : fid;
                        app.webFolderQueue.push_back(op);
                    }
                    break;
                case Action::MoveSpace:
                    if (pickedAction.rfind("space:", 0) == 0) {
                        const std::string sp = pickedAction.substr(6);
                        app.requestRefileId = targetId;
                        app.requestRefileSpace = sp == "none" ? std::string() : sp;
                    }
                    break;
                case Action::Halt:
                    app.request_halt(targetId, hanabi::halt::Intent::Halt, app.focusedPane);
                    break;
                case Action::HaltSubtree:
                    app.request_halt(targetId, hanabi::halt::Intent::HaltSubtree, app.focusedPane);
                    break;
                case Action::Resume:
                    app.request_halt(targetId, hanabi::halt::Intent::Resume, app.focusedPane);
                    break;
                case Action::Divider:
                    break;
            }
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
            return;
        }
        if (result.dismissed || result.cancelled) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            if (hanabi::latency::trace_on())
                std::fprintf(stderr, "[latency] row menu closed (presented=%llu dismissed=%d cancelled=%d)\n",
                             static_cast<unsigned long long>(hanabi::latency::presented_frames()),
                             result.dismissed ? 1 : 0, result.cancelled ? 1 : 0);
            app.close_row_menu();
        } else if (hanabi::latency::trace_on()) {
            std::fprintf(stderr, "[latency] row menu built (presented=%llu)\n",
                         static_cast<unsigned long long>(hanabi::latency::presented_frames()));
        }
    }

    static hanabi::surface::MenuKeys menu_keys_for(AppComponent& app) {
        return take_menu_keys(app);
    }

    static constexpr const char* kFolderMenuPrefix = "\x1f" "folder:";

    // A web-app folder header's menu: Rename... and Delete Folder (the
    // threads are not deleted; the server nulls their placement and they fall
    // back to Recents).
    // The list options menu (the filter button by the sidebar search; the
    // reference's List options, 0.8.9 D123028453 / puffin_gaps.md D54): the
    // automated-threads filter, then a Last active section -- Any time /
    // Today / Yesterday / Choose date… -- that writes the same `last_active:`
    // token the search field reads, so typing it and picking it are one
    // filter. The row in force carries a tick.
    static constexpr const char* kListMenuId = "\x1f" "list";
    static constexpr const char* kBulkMoveMenuId = "\x1f" "bulk-move";
    static constexpr const char* kSpaceMenuPrefix = "\x1f" "space:";
    // A Space header's menu: Space settings… (the reference's header menu).
    void render_space_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        const std::string spaceId = app.rowMenuViewId.substr(std::string(kSpaceMenuPrefix).size());
        std::vector<hanabi::surface::MenuItem> items;
        hanabi::surface::MenuItem settings{"Space settings\xe2\x80\xa6", "space_menu_settings", false, false};
        settings.action_id = "settings";
        items.push_back(std::move(settings));
        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        const std::string scope = "space:" + spaceId;
        hanabi::surface::MenuResult result;
        std::string pickedAction;
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "space_menu", items, app.rowMenuX,
                                              app.rowMenuY, static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            (void)menu_keys_for(app);
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8894, "space_menu", app.nativeRowMenu, scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = app.nativeRowMenu.action_of(result.activated);
        } else {
            result = hanabi::surface::context_menu(ctx, uiRoot, 8894, metrics, app.rowMenuX, app.rowMenuY,
                                                   "SPACE", "space_menu", items, app.menuCursor,
                                                   menu_keys_for(app), hanabi::surface::kContextMenuLayer,
                                                   std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = items[result.activated].action_id;
        }
        if (result.activated != hanabi::surface::kNoMenuRow || result.dismissed || result.cancelled) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
            if (pickedAction == "settings") app.open_space_settings(spaceId);
        }
    }
    void render_list_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        const bool hidingAuto = app.collapsedFolders.count(kHideAutoKey) > 0;
        const std::string active = hanabi::sidebar_query::last_active_value(app.searchQuery);
        const bool isDate = !active.empty() && active != "today" && active != "yesterday";
        const auto tick = [](std::string label, bool on) {
            return on ? label + "  \xe2\x9c\x93" : label;
        };
        std::vector<hanabi::surface::MenuItem> items;
        const auto add = [&](std::string label, const char* dbg, const char* action) {
            hanabi::surface::MenuItem m{std::move(label), dbg, false, false};
            m.action_id = action;
            items.push_back(std::move(m));
        };
        // Automations (the reference's switch): threads an automation started
        // are kept off the list by default; the count says what the switch
        // governs before the click, "none" when there is nothing to show.
        add(app.bulk.selecting ? std::string("Done selecting") : std::string("Select threads\xe2\x80\xa6"),
            "list_menu_select", "select");
        items.push_back(hanabi::surface::MenuItem::divider("list_menu_select_rule"));
        add(tick(app.automationCount == 0
                     ? std::string("Automations \xc2\xb7 none")
                     : "Automations \xc2\xb7 " + std::to_string(app.automationCount),
                 app.showAutomation),
            "list_menu_automations", "automations");
        // The older, opt-in filter by title shape ("Schedule:" / "-tick").
        add(tick("Hide scheduled threads", hidingAuto), "list_menu_hide_auto", "hide_auto");
        items.push_back(hanabi::surface::MenuItem::divider("list_menu_rule"));
        {
            hanabi::surface::MenuItem head{"Last active", "list_menu_last_active", false, true};
            items.push_back(std::move(head));
        }
        add(tick("Any time", active.empty()), "list_menu_any_time", "any");
        add(tick("Today", active == "today"), "list_menu_today", "today");
        add(tick("Yesterday", active == "yesterday"), "list_menu_yesterday", "yesterday");
        add(tick(isDate ? "On " + active + "\xe2\x80\xa6" : std::string("Choose date\xe2\x80\xa6"), isDate),
            "list_menu_choose_date", "date");
        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        const std::string scope = "list";
        hanabi::surface::MenuResult result;
        std::string pickedAction;
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "list_menu", items, app.rowMenuX,
                                              app.rowMenuY, static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            (void)menu_keys_for(app);
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8893, "list_menu", app.nativeRowMenu,
                                                        scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = app.nativeRowMenu.action_of(result.activated);
        } else {
            result = hanabi::surface::context_menu(ctx, uiRoot, 8893, metrics, app.rowMenuX, app.rowMenuY,
                                                   "LIST", "list_menu", items, app.menuCursor,
                                                   menu_keys_for(app), hanabi::surface::kContextMenuLayer,
                                                   std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = items[result.activated].action_id;
        }
        if (result.activated != hanabi::surface::kNoMenuRow) {
            namespace sq = hanabi::sidebar_query;
            if (pickedAction == "select") {
                if (app.bulk.selecting) {
                    app.bulk.requestEnd = true;
                    app.bulk.endReason = "menu";
                } else {
                    app.bulk.selecting = true;
                }
            } else if (pickedAction == "automations") {
                app.showAutomation = !app.showAutomation;
            } else if (pickedAction == "hide_auto") {
                if (hidingAuto) app.collapsedFolders.erase(kHideAutoKey);
                else app.collapsedFolders.insert(kHideAutoKey);
            } else if (pickedAction == "any") {
                app.searchQuery = sq::with_last_active(app.searchQuery, "");
            } else if (pickedAction == "today" || pickedAction == "yesterday") {
                app.searchQuery = sq::with_last_active(app.searchQuery, pickedAction);
            } else if (pickedAction == "date") {
                app.renameOpen = true;
                app.renameSessionId = std::string(model::kLastActiveDatePrompt);
                app.renameDraft = isDate ? active : std::string();
                app.renameError.clear();
            }
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
            return;
        }
        if (result.dismissed || result.cancelled) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
        }
    }

    void render_folder_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        const std::string folderId = app.rowMenuViewId.substr(std::string(kFolderMenuPrefix).size());
        const api::folders::Folder* target = app.webFolders.find(folderId);
        if (target == nullptr) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, -1);
            app.close_row_menu();
            return;
        }
        std::vector<hanabi::surface::MenuItem> items;
        {
            hanabi::surface::MenuItem r{"Rename Folder\xe2\x80\xa6", "folder_menu_rename", false, false};
            r.action_id = "rename";
            items.push_back(std::move(r));
            hanabi::surface::MenuItem d{"Delete Folder", "folder_menu_delete", true, false};
            d.action_id = "delete";
            items.push_back(std::move(d));
        }
        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        const std::string scope = "folder:" + folderId;
        const std::string folderName = target->name;
        hanabi::surface::MenuResult result;
        std::string pickedAction;
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "folder_menu", items,
                                              app.rowMenuX, app.rowMenuY,
                                              static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            (void)menu_keys_for(app);
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8892, "folder_menu",
                                                        app.nativeRowMenu, scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = app.nativeRowMenu.action_of(result.activated);
        } else {
            result = hanabi::surface::context_menu(
                ctx, uiRoot, 8892, metrics, app.rowMenuX, app.rowMenuY, "FOLDER", "folder_menu",
                items, app.menuCursor, menu_keys_for(app), hanabi::surface::kContextMenuLayer,
                std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = items[result.activated].action_id;
        }
        if (result.activated != hanabi::surface::kNoMenuRow) {
            if (pickedAction == "rename") {
                app.renameOpen = true;
                app.renameSessionId = std::string(model::kRenameFolderPrefix) + folderId;
                app.renameDraft = folderName;
                app.renameError.clear();
            } else if (pickedAction == "delete") {
                AppComponent::WebFolderOp op;
                op.kind = AppComponent::WebFolderOp::Kind::Delete;
                op.id = folderId;
                op.name = folderName;
                for (const auto& [sid, fid] : app.webFolders.membership)
                    if (fid == folderId) op.members.push_back(sid);
                std::sort(op.members.begin(), op.members.end());
                app.webFolderQueue.push_back(op);
            }
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
            return;
        }
        if (result.dismissed || result.cancelled) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
        }
    }

    // The shelf row's menu: the reference's SmartViewRow menu, item for item
    // and rule for rule. Rename is offered on a view the reader made and
    // withheld on a built-in (a built-in is re-adopted from its definition at
    // launch, so a new name would revert). Delete IS offered on a built-in --
    // it sticks in the store's removed list -- and Restore Default Views is
    // the way back, offered only while some built-in is missing (an item that
    // can do nothing is an item a reader tries once and stops trusting). Save
    // Current Filter As... snapshots what the reader is looking at NOW through
    // the same prompt the shelf header uses. Every action acts on the view the
    // menu was opened on, never on whichever view is lit.
    void render_view_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                          AppComponent& app) {
        auto& store = Settings::get().saved_views_mut();
        const hanabi::views::SavedView* target = store.find(app.rowMenuViewId);
        if (target == nullptr) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, -1);
            app.close_row_menu();
            return;
        }
        enum class Action { Rename, Delete, SaveCurrent, RestoreDefaults };
        std::vector<Action> actions;
        std::vector<hanabi::surface::MenuItem> items;
        // Stable action ids, resolved against the snapshot on the native arm
        // (see render_row_menu).
        const auto add = [&](const char* label, const char* name, Action a,
                             const char* actionId, bool destructive = false) {
            hanabi::surface::MenuItem m{label, name, destructive, false};
            m.action_id = actionId;
            items.push_back(std::move(m));
            actions.push_back(a);
        };
        if (!target->builtIn)
            add("Rename\xe2\x80\xa6", "view_menu_rename", Action::Rename, "rename");
        add("Delete", "view_menu_delete", Action::Delete, "delete", true);
        add("Save Current Filter As\xe2\x80\xa6", "view_menu_save_current",
            Action::SaveCurrent, "save_current");
        if (store.has_deleted_built_ins())
            add("Restore Default Views", "view_menu_restore_defaults",
                Action::RestoreDefaults, "restore_defaults");

        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        const std::string viewId = target->id;
        const std::string viewName = target->name;
        const std::string scope = "view:" + viewId;
        hanabi::surface::MenuResult result;
        std::string pickedAction;
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "view_menu", items,
                                              app.rowMenuX, app.rowMenuY,
                                              static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            (void)menu_keys_for(app);  // AppKit's keys; see render_row_menu
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8891, "view_menu",
                                                        app.nativeRowMenu, scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = app.nativeRowMenu.action_of(result.activated);
        } else {
            result = hanabi::surface::context_menu(
                ctx, uiRoot, 8891, metrics, app.rowMenuX, app.rowMenuY, "VIEW",
                "view_menu", items, app.menuCursor, menu_keys_for(app),
                hanabi::surface::kContextMenuLayer, std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = items[result.activated].action_id;
        }

        if (result.activated != hanabi::surface::kNoMenuRow) {
            std::size_t row = hanabi::surface::kNoMenuRow;
            for (std::size_t i = 0; i < items.size(); ++i)
                if (!pickedAction.empty() && items[i].action_id == pickedAction) row = i;
            if (row == hanabi::surface::kNoMenuRow || items[row].disabled) {
                if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
                return;
            }
            switch (actions[row]) {
                case Action::Rename:
                    // The same prompt as a conversation's rename, on the
                    // view's id; the modal's confirm writes the store.
                    app.renameOpen = true;
                    app.renameSessionId =
                        std::string(model::kRenameViewPrefix) + viewId;
                    app.renameDraft = viewName;
                    app.renameError.clear();
                    break;
                case Action::Delete:
                    delete_view(app, store, viewId);
                    break;
                case Action::SaveCurrent:
                    app.renameOpen = true;
                    app.renameSessionId = model::kSaveViewPrompt;
                    app.renameDraft = hanabi::views::derived_name(
                        store.resolve(app.savedViewId.empty()
                                          ? std::optional<std::string_view>{}
                                          : std::optional<std::string_view>{app.savedViewId}),
                        app.currentWorkspace, app.searchQuery);
                    app.renameError.clear();
                    break;
                case Action::RestoreDefaults:
                    if (store.restore_defaults() > 0) Settings::get().save_views();
                    break;
            }
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
            return;
        }
        if (result.dismissed || result.cancelled) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.close_row_menu();
        }
    }

    // Delete a shelf, and move off it if it was the one being shown --
    // resolved through the store rather than assumed to be Home, so this
    // stays right if Home is gone too (the store's resolve already answers
    // that case; there is no second opinion here). The selection is
    // persisted with the store so a restart lands on the same shelf.
    static void delete_view(AppComponent& app, hanabi::views::Store& store,
                            const std::string& viewId) {
        const hanabi::views::SavedView* v = store.find(viewId);
        if (v == nullptr) return;
        const bool wasBuiltIn = v->builtIn;
        const std::optional<SmartView> builtInView =
            wasBuiltIn ? smart_view_of(viewId) : std::optional<SmartView>{};
        if (!store.remove(viewId)) return;
        Settings::get().save_views();
        const bool wasLit = wasBuiltIn
                                ? (app.savedViewId.empty() && builtInView &&
                                   app.view == *builtInView)
                                : app.savedViewId == viewId;
        if (!wasLit) return;
        const hanabi::views::SavedView& next = store.resolve(std::nullopt);
        if (next.builtIn) {
            app.savedViewId.clear();
            Settings::get().set_selected_view("");
            if (const auto sv = smart_view_of(next.id)) app.view = *sv;
        } else {
            app.savedViewId = next.id;
            Settings::get().set_selected_view(next.id);
            if (app.view != SmartView::Chat) app.view = SmartView::Home;
        }
    }

    // The built-in shelf rows are drawn by name; this is the one map from a
    // built-in's store id to the SmartView its row lights.
    static std::optional<SmartView> smart_view_of(std::string_view builtInId) {
        if (builtInId == hanabi::views::kHomeId) return SmartView::Home;
        if (builtInId == hanabi::views::kBlockedId) return SmartView::Blocked;
        if (builtInId == hanabi::views::kReviewId) return SmartView::Review;
        if (builtInId == hanabi::views::kPinnedId) return SmartView::Starred;
        if (builtInId == hanabi::views::kArchivedId) return SmartView::Archived;
        return std::nullopt;
    }
    static std::string_view built_in_id_of(SmartView view) {
        switch (view) {
            case SmartView::Home: return hanabi::views::kHomeId;
            case SmartView::Blocked: return hanabi::views::kBlockedId;
            case SmartView::Review: return hanabi::views::kReviewId;
            case SmartView::Starred: return hanabi::views::kPinnedId;
            case SmartView::Archived: return hanabi::views::kArchivedId;
            default: return {};
        }
    }

    // ---- MEASURED Puffin sidebar geometry (PUFFIN_SPEC.md + ref/01_home.png)
    // Every number here was read off the reference, not chosen. The unfolded
    // column stacks in exactly this order, and the sum is the list's top edge:
    //   kSbTitlebarH 36 | kSbStripH 28 | views 4 + 6*32 | rule 4 | search 32 |
    //   kSbListGap 4  ->  list at y=300, first glyph centre y=316
    static constexpr float kSbTitlebarH = 36.0f;
    static constexpr float kSbStripH = 28.0f;
    static constexpr float kSbViewsTopPad = 4.0f;
    static constexpr float kSbViewRowH = theme::chrome::ROW;
    // The selected fill is shorter than the pitch and rounded; both measured
    // off the reference (fill y69..97 inside a row starting at 68, first row
    // x3..276 against a middle of x0..278).
    static constexpr float kSbViewFillInset = 3.0f;
    // Where the fill's own box starts inside the pitch, and how far its
    // content is padded from that box's top. They move in opposite directions
    // by design: the fill was a pixel above the reference's while the label,
    // the icon and the row's whole content were exactly on it, so the two have
    // to be adjusted together or a fix to one is a regression in the other.
    static constexpr float kSvFillTop = 1.0f;
    static constexpr float kSvPadTop = 6.0f;
    // The pitch stays 32 even though the reference's own is ~32.2: it is a
    // SwiftUI layout captured at 2x and halved, so its rows sit on fractional
    // rows that no integer pitch matches -- 32 puts Blocked and Review exactly
    // right and Archived 1px high, 32.2 the other way round. 32 wins because
    // this constant ALSO sets where the session list starts, and a fractional
    // pitch moved every row of the list a pixel down: sidebar 10.89% -> 13.01%,
    // list 14.25% -> 17.18%. Six view rows are not worth twenty list rows.
    static constexpr float kSbViewFillRadius = 5.0f;
    static constexpr int kSbViewRows = 6;
    static constexpr float kSbRuleH = theme::chrome::SPACE_1;
    static constexpr float kSbSearchH = hanabi::control::kComfortableHitTarget + 14.0f;
    static constexpr float kSbFieldH = hanabi::control::kComfortableHitTarget + 6.0f;
    static constexpr float kSbListGap = theme::chrome::SPACE_1;
    static constexpr float kSbFooterH = theme::chrome::HIT;
    static constexpr float kSbInset = 9.0f;
    // ---- shared count-column geometry (gap #18: afterhours has no flex-grow)
    // The view rows and the session rows both show a right-aligned count. To
    // land every count at the SAME right-edge x, we reserve one count-column
    // width + one right inset consistently and size the preceding label column
    // in PIXELS (label = panelW − left − reserved), so the count box always
    // starts at the same x regardless of section. This is the best we can do
    // without flex-grow, and it makes the count families flush to one edge.
    static constexpr float kCountRightPad = 9.0f;  // inset from panel right
    // Folded (rail) icon column: one left inset + one slot width shared by the
    // header collapse toggle AND every smart-view icon, so glyphs (which
    // draw_fg centers in their slot) line up on ONE flush-left vertical line.
    // Inset ~ the unfolded content's left padding; slot = the toggle btn box.
    static constexpr float kRailIconInset = 14.0f;
    static constexpr float kRailIconSlot = 28.0f;
    // Defect #2: cap the rows shown in an expanded group at kBucketCap; beyond
    // that a "Show N more…" expander row is rendered instead of the full wall,
    // so no single time-bucket / folder dumps a 90-row scroll-pit on first
    // open. 12 fills a typical viewport-worth of rows while staying scannable.
    // The expander row is given a fixed id offset near the TOP of a group's
    // id slot so it never collides with a capped body row (base+1..base+12).
    static constexpr int kBucketCap = 12;
    static constexpr int kMoreRowIdOffset = 199;
    static constexpr int kSpacerAboveIdOffset = 197;
    static constexpr int kSpacerBelowIdOffset = 198;
    // The fixed on-screen height of one session row — the MEASURED Puffin
    // pitch. Used by the fill-the-viewport cap so the list reaches the footer.
    // 34, from the reference's own measurement of its row
    // (SessionRowView.measuredHeight: 6pt above, 6 below, and the text's
    // resolved line height between). hanabi's chrome ROW is 32, which is the
    // rest of the app's control pitch -- the sidebar row is its own thing.
    static constexpr float kRowHeight = 34.0f;
    // The snippet line a row grows while the list is being searched.
    static constexpr float kSnippetH = 16.0f;
    // A session row's left inset and its leading status-glyph slot. Puffin puts
    // the glyph's centre at x=15.5 and the title's first ink at x=28, so the
    // slot is 13 wide from kSbInset.
    static constexpr float kRowLeftInset = kSbInset;
    static constexpr float kGlyphW = 13.0f;   // leading status glyph slot
    // kRowTitlePad DOES NOT PLACE THE TITLE, and it is no longer asked to.
    // afterhours draws a label's text from the ELEMENT's own rect plus its
    // private 5px text margin and ignores the element's padding entirely
    // (afterhours_gaps.md #85, #91) — measured here: built at 6, 7 and 20 the
    // captures are byte-identical except where the wider budget re-ellipsized
    // three rows. So this constant is a WIDTH budget for fit_to_width and
    // nothing else, the `.with_padding` that used to sit on the title element
    // is GONE rather than left in as decoration (it would have moved every
    // title six pixels right the day #85 is fixed upstream), and the title's
    // first ink lands at kRowLeftInset + kGlyphW + kAhTextInset + kRowTitleLead.
    //
    // Without the lead that is 27, and the reference's is 28. That one pixel,
    // uniform across all nineteen visible rows, was the whole of the list
    // region's remaining parity headroom: six rounds read the comment above,
    // believed the text was at 28, measured the ink as 77-86% of the
    // reference's and concluded rasterizer. kRowTitleLead is the pixel,
    // applied as a MARGIN — which moves an element and its text together, the
    // way render_snippet below already documents and the way gap #85's escape
    // list wrongly rules out.
    static constexpr float kRowTitlePad = 6.0f;
    static constexpr float kRowTitleLead = 1.0f;
    // Ellipsize by MEASURED width, not by a chars-times-average-advance
    // budget: the estimate is calibrated to one font at one size, so it either
    // clips a title early or overflows the column when either changes.
    // Only the rows in the viewport reach this, so the cost is bounded by
    // viewport height rather than by list size.
    // Ellipsize `text` to fit `maxW` at font size `px`, memoized.
    //
    // The ALGORITHM is hanabi::text::fit_to_width (src/util/ellipsize.h), which
    // is where the note on why it stopped being a linear scan lives. What is
    // here is the other half of the fix, and the bigger one: a row's title, its
    // font size and its column width are all the same this frame as last, and
    // an idle frame should re-measure nothing at all.
    //
    // The cache is keyed on the WHOLE argument tuple of a pure function, so it
    // cannot go stale on its own -- a changed title is a different key, not an
    // invalid entry, and there is nothing to invalidate on a theme change or a
    // catalog refresh. The one thing that DOES invalidate it is a font swap,
    // which changes no key at all (src/util/text_epoch.h); the shared cache
    // handles that, which is half the reason this is no longer a hand-rolled
    // map.
    //
    // The other half is the BOUND. This used to hold 4096 entries and CLEAR
    // itself on reaching them, which is the wrong shape twice over: a clear
    // throws away the resident rows along with the tail, and it does it at the
    // moment the working set is largest. The working set is not the 38 rows on
    // screen -- the sidebar's collapse is ANIMATED, so every frame of a fold
    // draws those rows at a different width and mints a new key each time.
    // Measured, six folds: 220 entries, ~30 per fold. That is 130 folds from a
    // wholesale clear, and it arrives with no warning and no symptom except a
    // cold frame.
    //
    // src/util/text_cache.h evicts the least recently used one instead, and
    // holds the rows drawn every frame however long the tail gets -- the
    // property tests/unit/test_text_cache.cpp calls "a resident working set
    // survives a scan". Its lookup is heterogeneous, which the hand-rolled
    // version was too and for a reason worth keeping written down: a first
    // version built an owning key to search with and returned the hit by
    // value, and `sample` still put this function at 15% of the main thread
    // afterwards, because replacing quadratic measurement with a pair of
    // mallocs is a smaller win than it sounds.
    //
    // The returned reference is valid until the next call that MISSES. Every
    // caller hands it straight to with_label, which copies, so nothing
    // outlives its entry.
    static const std::string& fit_to_width(std::string_view text, float px,
                                           float maxW) {
        static const std::string kEmpty;
        if (maxW <= 0.0f) return kEmpty;

        // 512: the 38 resident rows, plus room for several folds' worth of
        // intermediate animation widths before the oldest of them is dropped.
        constexpr std::size_t kFitEntries = 512;
        static hanabi::text::TextKeyCache<std::string> cache(kFitEntries);

        if (const std::string* hit = cache.find(text, px, maxW)) {
            hanabi::prof::tick("cache.fit_hit");
            return *hit;
        }
        hanabi::prof::tick("cache.fit_miss");

        const std::string owned{text};
        std::string fitted = hanabi::text::fit_to_width(
            owned, maxW, [px](const char* s) { return theme::text_px(s, px); });
        const std::string& out =
            cache.put(text, px, maxW, std::move(fitted));
        hanabi::prof::gauge("cache.fit_entries", cache.size());
        return out;
    }

    // The collapsedFolders sentinel that folds the VIEWS section. Reusing that
    // set keeps this out of AppComponent, which several systems share.
    static constexpr const char* kViewsKey = "__views__";
    // Sentinel for the search row's filter toggle: hide automated/cron rows.
    static constexpr const char* kHideAutoKey = "__hide_automated__";
    // Where the scrollable list starts, measured down from the sidebar's top.
    // This is the SUM of the fixed column above it, so the drop-zone line, the
    // scroll extent and the rendered rows can never disagree about where the
    // list is — the previous hand-maintained constant drifted from the widgets.
    static float scroll_top_offset(bool viewsOpen) {
        return kSbTitlebarH + kSbStripH +
               (viewsOpen ? kSbViewsTopPad +
                                kSbViewRowH * static_cast<float>(kSbViewRows)
                          : 0.0f) +
               kSbRuleH + kSbSearchH + kSbListGap;
    }
    // ---- text helpers ----


    // Compact right-aligned per-row timestamp derived from `updated_at`
    // (relative to `now`). Recent rows read as a relative age ("now","5m",
    // "3h","2d","4w"); anything older than the finest week bucket reads as an
    // absolute short date ("Jul 28") so a year-old row isn't a giant "58w".
    // Returns "" for an unknown (0) or future timestamp so the slot stays
    // blank rather than lying. Pure + now-injected for headless testing.
    static std::string row_time_label(int64_t updated_at, int64_t now) {
        if (updated_at <= 0 || updated_at > now) return "";
        return ecs::model::sidebar_age(updated_at, now);
    }

    // ---- display-only title normalization (defect #10: "[P]" prefix leak) --
    // Real + mock rows use the app's title convention where a leading "[P] "
    // (parked / needs-you) drives the row's RED attention triangle via the
    // state model (http_client.cpp derive_state keys the parked state off this
    // exact prefix; the mock hands the same shape). Once that glyph is drawn,
    // the literal "[P] " in the title text is redundant noise sitting right
    // next to the shape that already means the same thing. So for DISPLAY only
    // we strip a single leading "[P] " (or bare "[P]"). This never mutates the
    // underlying SessionSummary — the state/tag/glyph derivation still sees the
    // original title, so the attention triangle is unchanged; we only clean the
    // string handed to the row's title label. Conservative: strips exactly one
    // leading occurrence, case-sensitive, so it can't chew into real titles.
    static std::string strip_parked_prefix(const std::string& title) {
        return fmtutil::display_title(title);  // shared canonical impl
    }
    // The same answer without the copy, for the per-row render path. The view
    // aliases `title`, which lives in app.sessions and outlives the call.
    static std::string_view display_title_view(const std::string& title) {
        return fmtutil::display_title_view(title);
    }

    // ---- automated / scheduled row detection -------------------------------
    // A real backend mixes human conversations with scheduled/cron sessions
    // ("Schedule: nightly backfill", "kicker-tick", "continuous-triage-tick").
    // This answers ONE question, for ONE caller: the search row's explicit
    // "hide automated rows" toggle, which the reader turns on when they want
    // them gone.
    //
    // It used to also de-emphasize every such row unasked — a fainter title
    // and a separate "automated" glyph in the status slot — and that was a
    // guess with no design behind it. Puffin draws `kicker-tick` exactly like
    // every other row (ref/01_home.png, row 3: the same blue arc as the two
    // live runs around it), because a scheduled thread that is RUNNING is a
    // thread that is running; how it was started is not its status. Worse, the
    // rule decided a row's whole appearance from the SHAPE OF ITS TITLE, so
    // renaming a thread changed what the list said about it, and a blocked
    // cron tick — the one that most wants you — read as the quietest row on
    // screen. An opt-in filter is the honest form of the same idea: the reader
    // says "not now", rather than the client deciding some threads matter less.
    //
    // The heuristic itself is `ecs::model::is_automated_title` (sidebar_buckets
    // .h), which is where the collection that applies it now lives.
    //
    // ASCII-lowercase a copy (search is case-insensitive; titles are UTF-8 but
    // case-folding only the ASCII range is sufficient for these labels).
    static std::string lower(const std::string& s) {
        return fmtutil::to_lower(s);
    }

    // Draw a small folder chevron: pointing DOWN when expanded, RIGHT when
    // collapsed (mirrors the mock, whose .chev rotates -90deg on .collapsed).
    // Drawn as a filled triangle so it stays crisp without needing a separate
    // rotated atlas cell (the atlas has no chevron-right).
    static void draw_chevron(RectangleType rect, bool collapsed,
                             theme::Color c) {
        hanabi::glyph::chevron(rect, collapsed, c);
    }

    // ---- attention model helpers ----
    // Delegate the pure classification to the graphics-free, headlessly-tested
    // ecs::model layer so the tested logic IS the shipped logic.
    static bool is_attention(api::ThreadState s) {
        return ecs::model::is_attention(s);
    }
    // The smart-view counts the shelf actually badges, in ONE pass.
    //
    // This was two passes computing four numbers, of which two were thrown
    // away. blocked_count() walked app.sessions for the blocked total; the
    // caller then walked it again for review, starred and archived. Starred
    // and archived went nowhere -- Pinned and Archived carry NO badge in
    // either client (`SmartView.showsAttentionBadge` is false for them) and
    // both rows pass -1. A comment said "other things read them"; nothing
    // does, and nothing has for as long as the rows have passed -1.
    //
    // So: one traversal instead of two, and two predicates per session
    // instead of four. The second pass was not merely redundant work, it paid
    // the cache misses over again -- by the time it started, the first had
    // long since evicted the front of a 2000-element catalog.
    //
    // It is STILL O(catalog) per frame and that is deliberate. The honest
    // alternative is a cache, and a cache here must be invalidated by every
    // writer of the sessions vector: the star toggle, the archive toggle, the
    // mute toggle, the loader's refetch, a toast's undo. A stale count is a
    // smart view that says 6 and lists 5, which is precisely the class of
    // regression this work is not allowed to introduce. All the remaining
    // linear work in this file together measures at ~26ns per session per
    // frame (docs/perf/SIDEBAR.md) -- 0.05ms at 2000 sessions, under the noise
    // floor. Halving it is free; risking a wrong number to remove it is not.
    struct ViewCounts {
        int blocked = 0;
        int review = 0;
    };
    static ViewCounts view_counts(const AppComponent& app) {
        ViewCounts c;
        for (const auto& s : app.sessions) {
            if (ecs::model::in_blocked_view(s)) ++c.blocked;
            if (s.state == api::ThreadState::Ready) ++c.review;
        }
        return c;
    }

    // One vocabulary, shared with the tab strip: ecs::model::StatusGlyph.
    using SidebarGlyph = ecs::model::StatusGlyph;
    static constexpr float kCountTextPad = 6.0f;
    // The library's own label inset, by its own name since upstream cc26cbc.
    static constexpr float kAhTextInset = afterhours::ui::kTextInset;
    static float count_font_px() { return theme::type::SM; }
    static constexpr float kBadgeD = 16.0f;
    static float badge_font_px() { return theme::type::SM; }
    static constexpr float kBadgeLift = 2.0f;
    static constexpr float kBadgePadX = 5.0f;
    static float view_label_px() { return theme::type::CHROME_BODY; }
    static constexpr float kViewIconPx = 15.0f;
    static constexpr float kViewLabelGap = theme::chrome::SPACE_2;
    static float views_head_px() { return theme::type::LABEL; }
    static float search_px() { return theme::type::ROW; }
    static constexpr float kBadgeRightPad = theme::chrome::SPACE_3;

    static SidebarGlyph sidebar_glyph(const api::SessionSummary& s) {
        return ecs::model::status_glyph(s);
    }

    static theme::Color mark_color(SidebarGlyph glyph) {
        return hanabi::status_mark::color_for(glyph);
    }

    // The mute mark: a small ring with a slash through it, the universal
    // "silenced". The icon atlas has no bell (see the smart-view note below),
    // and an emoji bell is not in the UI font, so it is drawn from primitives.
    static void draw_mute_mark(RectangleType rect, theme::Color c) {
        // Sits toward the slot's right with a gap before the star, matching how
        // the star insets itself from the timestamp.
        const float cx = rect.x + rect.width - hanabi::viewport::px(12.0f);
        const float cy = rect.y + rect.height * 0.5f - hanabi::viewport::px(1.0f);
        const float r = hanabi::viewport::px(5.0f);
        afterhours::draw_circle_lines(static_cast<int>(cx),
                                      static_cast<int>(cy), r, c);
        const float d = r * 0.72f;
        afterhours::draw_line_ex(afterhours::vec2{cx - d, cy + d},
                                 afterhours::vec2{cx + d, cy - d},
                                 hanabi::viewport::px(1.5f), c);
    }

    // The mark's ink lives in src/ui/status_mark.h so the tab strip draws the
    // same picture from the same source rather than a second copy of it.
    static void draw_mark(RectangleType rect, SidebarGlyph glyph,
                          theme::Color bg, bool failed = false,
                          const hanabi::mm3::Moment& moment = {}) {
        hanabi::status_mark::draw(rect, glyph, bg, failed, moment);
    }

    // ---- MM3 row moments (ui/mm3_marks.h; the reference's SessionRowView,
    // D123167028 / D123182666): the finish wave, thinking, stale. Only a row
    // being drawn has a memory, as only a row on screen has a SwiftUI @State:
    // a row scrolled away and back starts fresh and never waves late.
    struct RowPhaseMemo {
        hanabi::mm3::RunPhase phase;
        double waveStart = -1.0;
        unsigned seen = 0;
    };
    std::unordered_map<std::string, RowPhaseMemo> rowPhases_;
    unsigned rowPhaseFrame_ = 1;

    void sweep_row_phases() {
        if (!hanabi::status_mark::mm3_on()) {
            if (!rowPhases_.empty()) rowPhases_.clear();
            return;
        }
        ++rowPhaseFrame_;
        for (auto it = rowPhases_.begin(); it != rowPhases_.end();)
            if (it->second.seen + 1 < rowPhaseFrame_) {
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
                hanabi::status_mark::row_marks_seen().erase(it->first);  // not drawn: nothing seen
#endif
                it = rowPhases_.erase(it);
            } else {
                ++it;
            }
    }

    hanabi::mm3::Moment row_moment(const api::SessionSummary& s, SidebarGlyph glyph, bool failed) {
        namespace m3 = hanabi::mm3;
        if (!hanabi::status_mark::mm3_on()) return {};
        // The row's OWN run (never a child's: the last event is its own clock).
        const bool runOpen = s.state == api::ThreadState::Running || s.state == api::ThreadState::Working;
        const m3::RunPhase now{glyph, runOpen};
        const double clock = hanabi::status_mark::mm3_motion().clock;
        RowPhaseMemo& memo = rowPhases_[s.id];
        if (memo.seen != 0 && memo.phase != now)
            // Only a real finish waves; anything else clears a wave in progress.
            memo.waveStart = m3::finishes(memo.phase, now) ? clock : -1.0;
        memo.phase = now;
        memo.seen = rowPhaseFrame_;
        m3::Moment mo;
        if (memo.waveStart >= 0.0) {
            const double t = clock - memo.waveStart;
            if (t < m3::anim(m3::Animation::Wave).duration) {
                mo.finishing = true;
                mo.finishSince = static_cast<float>(t);
            } else {
                memo.waveStart = -1.0;
            }
        }
        const std::int64_t lastEventMs = s.last_event_unix_ms.value_or(s.updated_at * 1000);
        const std::int64_t nowMs = static_cast<std::int64_t>(std::time(nullptr)) * 1000;
        mo.thinking = m3::thinking_now(glyph, runOpen, lastEventMs, nowMs);
        mo.stale = m3::stale_now(glyph, lastEventMs, nowMs);
#ifdef AFTER_HOURS_ENABLE_E2E_TESTING
        if (const auto mk = m3::mark_for(glyph, failed, mo)) {
            const auto& motion = hanabi::status_mark::mm3_motion();
            hanabi::status_mark::row_marks_seen()[s.id] = {
                *mk, m3::plays(*mk, motion.reduceMotion, motion.appActive, motion.windowVisible)};
        }
#else
        (void)failed;
#endif
        return mo;
    }

    // ---- Blocked smart-view nav icon (defect #5) ----
    // A warning-triangle glyph (outlined up-triangle + centered "bang"),
    // centered in the icon slot at `px` size. Used for the Blocked smart view
    // instead of the Lucide "blocked" no-entry sprite so the nav reads as
    // "attention / waiting on you" rather than "forbidden". Drawn (not
    // atlased) because the atlas has no waiting/attention glyph; it reuses the
    // per-row Blocked triangle's shape so the view + its rows match.
    static void draw_attention_icon(RectangleType rect, theme::Color c,
                                    float px) {
        const float cx = rect.x + rect.width * 0.5f;
        const float cy = rect.y + rect.height * 0.5f;
        const float dp = hanabi::viewport::px(px);
        const float hw = dp * 0.5f;          // half-width of the triangle base
        const float hh = dp * 0.44f;         // half-height (apex above center)
        const afterhours::vec2 apex{cx, cy - hh};
        const afterhours::vec2 bl{cx - hw, cy + hh};
        const afterhours::vec2 br{cx + hw, cy + hh};
        // Outlined triangle (3 stroked edges) so it reads as a warning sign,
        // not a solid alert. ~1.4px stroke matches the Lucide line weight.
        const float t = hanabi::viewport::px(1.4f);
        afterhours::draw_line_ex(apex, bl, t, c);
        afterhours::draw_line_ex(bl, br, t, c);
        afterhours::draw_line_ex(br, apex, t, c);
        // Exclamation "bang": a short vertical stroke + a dot below it,
        // centered in the triangle body.
        const float bangTop = cy - hh * 0.15f;
        const float bangBot = cy + hh * 0.42f;
        afterhours::draw_line_ex(afterhours::vec2{cx, bangTop},
                                 afterhours::vec2{cx, bangBot}, t, c);
        afterhours::draw_circle_v(afterhours::vec2{cx, cy + hh * 0.72f},
                                  t * 0.7f, c);
    }

    // ---- pointer-only activation ----
    // afterhours fires a focused element's click listener on Enter as well as
    // on a mouse click (systems.h: `has_focus(id) && pressed(WidgetPress)`),
    // and there is no click-activation mode that means "mouse only". The
    // window's initial focus lands on the first focusable element, which — now
    // that the sidebar opens with its rows rather than a header of buttons — is
    // the first view row. Enter would therefore switch the view out from under
    // the very keystroke the main pane's list cursor uses to OPEN a row.
    //
    // Taking the rows out of the tab order instead (`with_skip_tabbing`) is
    // worse: focus then lands on the search field, which silently swallows
    // every keystroke and the arrow keys with it. So the rows stay focusable
    // and the keystroke is filtered here. (FRICTION_LOG / gap #72 -- which is
    // the ring-at-rest premise only; the Enter collision it causes is ours.)
    static bool right_pressed_in(UIContext<InputAction>& ctx, const AppComponent& app, Entity& e) {
        if (!ctx.mouse.right_just_pressed) return false;
        if (app.rowMenuOpen || app.messageMenuOpen || app.paletteOpen || app.renameOpen || app.sessionSearchOpen ||
            app.companion.open || !app.viewerImagePath.empty() || app.showShortcuts || app.showBugReport)
            return false;
        if (!e.has<afterhours::ui::UIComponent>()) return false;
        const RectangleType r = afterhours::ui::detail::apply_ancestor_transform(
            e, e.get<afterhours::ui::UIComponent>().rect());
        return ctx.mouse.pos.x >= r.x && ctx.mouse.pos.x < r.x + r.width && ctx.mouse.pos.y >= r.y &&
               ctx.mouse.pos.y < r.y + r.height;
    }
    static bool pointer_click(UIContext<InputAction>& ctx, Entity& e) {
        if (!e.get<afterhours::ui::HasClickListener>().down) return false;
        // "Was the pointer on it" is the only reliable read: the listener can
        // fire a frame after the key that caused it, so testing the Enter key
        // here misses it. A mouse edge ON THIS WIDGET is required as well:
        // this frame's over it, or last frame's while it was hot (the
        // listener is read the frame after its edge). A keyboard fire has
        // no edge; a row that re-layout slid under the pointer after another
        // widget's click was not hot at that edge.
        if (ctx.mouse.just_pressed || ctx.mouse.just_released)
            return ctx.mouse_in_subtree(e.id);
        const PointerState& ps = pointer_state();
        return ps.edge_last_frame && ps.edge_hot != -1 &&
               ctx.contains_in_subtree(e.id, ps.edge_hot);
    }

    // ---- generic column spacer ----
    // afterhours has no margin between column children and no way to say "the
    // next child starts 4px lower", so every measured gap in the Puffin layout
    // is an empty div that exists only to occupy height.
    // The same idea one axis over, for a Row: afterhours has no margin between
    // row children either, so a measured horizontal gap is an empty div.
    void spacer_x(UIContext<InputAction>& ctx, Entity& parent, int id,
                  float w) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(1)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_spacer_x"));
    }

    void spacer(UIContext<InputAction>& ctx, Entity& parent, int id, float h) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_spacer"));
    }

    // ---- the hairline under the views block ----
    // Puffin puts a 1px rule at y=263, three px under the last view row.
    void section_rule(UIContext<InputAction>& ctx, Entity& parent) {
        spacer(ctx, parent, 10, kSbRuleH);
    }

    // ---- header / title bar ----
    // UNFOLDED: there is no header. Puffin's sidebar opens with bare window
    // colour where the OS traffic lights sit, and its first content is the
    // VIEWS strip. hanabi runs in a standard NSWindow, so the real dots are
    // drawn by the OS in that band — we reserve the height and draw nothing
    // (faux dots would double them in the shipping app; they are simply absent
    // from a headless capture, which is the one place they can't be matched).
    //
    // The three affordances the old brand row carried are not lost: the
    // collapse toggle moves to the VIEWS strip's right edge, and New task +
    // Settings move to the footer, where Puffin keeps its own icon cluster.
    //
    // FOLDED: unchanged — the thin rail keeps its single expand toggle.
    void render_header(UIContext<InputAction>& ctx, Entity& parent,
                       LayoutComponent& layout, bool folded) {
        if (!folded) {
            spacer(ctx, parent, 1, kSbTitlebarH);
            return;
        }
        auto header = div(ctx, mk(parent, 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(40)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                // Folded rail: LEFT-align the collapse toggle (cross-axis =
                // horizontal for a Column) so it sits at the same left inset as
                // the smart-view icons below, forming one flush-left column.
                .with_align_items(AlignItems::FlexStart)
                .with_justify_content(JustifyContent::FlexStart)
                .with_padding(Padding{.top = pixels(7), .right = pixels(8),
                                      .bottom = pixels(5),
                                      .left = pixels(kRailIconInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_header"));

        // Folded rail: a single expand toggle in the header column.
        auto collapseBtn = button(ctx, mk(header.ent(), 4),
            icon_btn_sprite("sidebar_open", "\xc2\xbb")
                .with_debug_name("sb_collapse"));
        hanabi::a11y::set_name(collapseBtn.ent(), "Collapse the sidebar");
        if (collapseBtn) {
            layout.sidebarCollapsed = !layout.sidebarCollapsed;
            Settings::get().set_sidebar_collapsed(layout.sidebarCollapsed);
        }
    }

    // ---- VIEWS section header strip ----
    // Measured: a 28px band filled a shade above the sidebar (#22222D), a
    // chevron at x=9, the word VIEWS at x=22, and a panel-toggle icon whose
    // glyph sits at x=255..270. The strip is the ONE filled surface in the
    // sidebar's chrome; everything else is the window colour.
    //
    // Clicking the strip folds the view rows away. That state lives in
    // collapsedFolders under a sentinel key rather than a new AppComponent
    // field: several systems share that component and adding to it is a
    // cross-owner change for what is one boolean.
    // Whether this sidebar is wide enough to leave the sheet a readable
    // column beside it. Mirrors the sheet's own rule; below it the sheet draws
    // its own pane list and owns the window.
    static bool hosts_settings(float sidebarW) {
        const float beside = hanabi::viewport::width() - sidebarW;
        return beside >= SettingsSystem::kMinSheetW +
                             hanabi::surface::kWindowMargin * 2.0f;
    }

    // "Search settings", in the sidebar under the shelf and above the pane
    // list -- where the reference draws it (SidebarColumn, captured at
    // bffecaf6) -- rather than at the top of the content pane. Same chrome
    // as the conversation search below it in the normal column, bound to
    // the settings query; the sheet learns the field's id through
    // hosted_search_field() and keeps routing Down/Enter as before.
    void render_settings_search(UIContext<InputAction>& ctx, Entity& parent,
                                AppComponent& app, float panelW) {
        auto wrap = div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbSearchH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::FlexEnd)
                .with_padding(Padding{
                    .top = pixels(kSbSearchH - kSbFieldH - 1.0f),
                    .right = pixels(kSbInset),
                    .bottom = pixels(0),
                    .left = pixels(kSbInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_search_row"));
        static afterhours::EntityID s_inputId =
            std::numeric_limits<afterhours::EntityID>::max();
        const bool focused =
            s_inputId != std::numeric_limits<afterhours::EntityID>::max() &&
            ctx.has_focus(s_inputId);
        const theme::Color fieldFill = theme::chrome::raised();
        float fieldW = panelW - 2.0f * kSbInset;
        if (fieldW < 60.0f) fieldW = 60.0f;
        auto field = div(ctx, mk(wrap.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(fieldW), pixels(kSbFieldH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(3), .right = pixels(4),
                                      .bottom = pixels(3), .left = pixels(4)})
                .with_custom_background(fieldFill)
                .with_custom_hover_bg(theme::hover_over(theme::chrome::raised()))
                .with_border(focused ? theme::focus_ring() : fieldFill,
                             pixels(focused ? 1.5f : 1.0f))
                .with_corner_radius(theme::chrome::RADIUS)
                .with_debug_name("settings_search_wrap"));
        spacer_x(ctx, field.ent(), 3, 6.0f);
        div(ctx, mk(field.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(7), pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "search", "\xf0\x9f\x94\x8d", theme::text_faint(), 12.0f,
                    -1.0f))
                .with_debug_name("settings_search_icon"));
        spacer_x(ctx, field.ent(), 4, 6.0f);
        const bool hasQuery = !app.settingsQuery.empty();
        const float textW = std::max(40.0f, fieldW - 8.0f - 20.0f - 12.0f);
        // The same imm::text_input the sheet's field was, so the focusable
        // child carries the same name and every script that says
        // `expect_focused settings_search` still names the same thing.
        auto searchEp = mk(field.ent(), 2);
        if (searchEp.first.get().has<afterhours::text_input::HasTextInputState>())
            edit_actions::apply_pending(static_cast<int>(searchEp.first.get().id),
                                        searchEp.first.get().get<afterhours::text_input::HasTextInputState>(),
                                        app.settingsQuery, edit_actions::app_clipboard());
        auto res = afterhours::ui::imm::text_input(
            ctx, searchEp, app.settingsQuery,
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(textW), pixels(hanabi::control::kComfortableHitTarget)})
                .with_transparent_bg()
                .with_custom_text_color(hasQuery ? theme::text_primary()
                                                 : theme::text_secondary())
                .with_font_size(search_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_placeholder("Search settings")
                .with_debug_name("settings_search"));
        hanabi::a11y::set_name(res.ent(), "Search settings");
        s_inputId = res.ent().id;
        hosted_search_field() = focusable_field(res.ent());
        const bool pressedInField =
            ctx.mouse.just_pressed &&
            res.ent().has<afterhours::ui::UIComponent>() &&
            afterhours::ui::is_mouse_inside(
                ctx.mouse.pos,
                res.ent().get<afterhours::ui::UIComponent>().rect());
        if (pressedInField &&
            app.settingsFocusZone != static_cast<int>(cat::Zone::Search)) {
            app.settingsFocusZone = static_cast<int>(cat::Zone::Search);
            app.settingsFocusIndex = 0;
        }
    }

    void settings_header(UIContext<InputAction>& ctx, Entity& parent,
                         float width) {
        div(ctx, mk(parent, 2),
            ComponentConfig{}
                .with_label("SETTINGS")
                .with_size(ComponentSize{pixels(width - kSbInset),
                                         pixels(kSbStripH)})
                .with_margin(Margin{.left = pixels(kSbInset)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_letter_spacing(0.8f)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sb_settings_header"));
    }

    void views_header(UIContext<InputAction>& ctx, Entity& parent,
                      AppComponent& app, LayoutComponent& layout,
                      float panelW) {
        const bool collapsed = app.collapsedFolders.count(kViewsKey) > 0;
        auto strip = div(ctx, mk(parent, 2),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbStripH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                // 6, not the sidebar's usual kSbInset of 9: the strip's own
                // chevron sits further left than every row below it. Measured
                // -- the reference's chevron spans x9..16 where a 9px inset
                // puts hanabi's at x12..18.
                .with_padding(Padding{.right = pixels(5),
                                      .left = pixels(7)})
                .with_custom_background(theme::chrome::sidebar())
                .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                // Clickable but NOT a keyboard-focus stop: afterhours parks
                // initial focus on the first focusable element and paints its
                // focus ring at rest, so whatever sits first in the sidebar
                // wears a blue box in every screenshot (FRICTION_LOG).
                .with_skip_tabbing(true)
                .with_roundness(0.0f)
                .with_debug_name("sb_views_head"));
        strip.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, strip.ent())) {
            if (collapsed) app.collapsedFolders.erase(kViewsKey);
            else app.collapsedFolders.insert(kViewsKey);
        }

        // The strip's ink is the same blue-tinted grey as the view labels
        // below it, not theme::text_faint: measured, the reference's VIEWS
        // peaks at (151,151,176) where text_faint is (100,100,112).
        const theme::Color tint = theme::text_faint();
        div(ctx, mk(strip.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                // 10 wide: the chevron is centred in it and the label follows
                // it in flow, so this one number sets both. 7 + 10 + the 5px
                // text inset nothing can turn off (gap #75) puts the label's
                // ink on the reference's x=22, and the chevron on its x9..16.
                .with_size(ComponentSize{pixels(10), pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([collapsed, tint](RectangleType rect) {
                    draw_chevron(rect, collapsed, tint);
                })
                .with_debug_name("sb_views_chevron"));
        // Fixed pixel width (gap #18: no flex-grow) so the toggle that follows
        // lands on the measured right edge instead of packing mid-strip.
        // Three 28-px buttons follow the label: save-view (+), sub-agents,
        // collapse -- the reference's header carries "+" and the sidebar
        // toggle; the sub-agents toggle is hanabi's.
        float labelW = panelW - 7.0f - 5.0f - 10.0f -
                       hanabi::control::kComfortableHitTarget * 3.0f;
        if (labelW < 20.0f) labelW = 20.0f;
        div(ctx, mk(strip.ent(), 2),
            ComponentConfig{}
                .with_label("VIEWS")
                .with_size(ComponentSize{pixels(labelW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(tint)
                .with_font_size(views_head_px())
                .with_letter_spacing(0.8f)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sb_views_label"));
        // "Save the current filter as a view" -- the reference's "+" on the
        // Views header (SmartViewSidebar.saveCurrentButton). It opens the
        // name prompt with a name derived from the lit shelf, the workspace
        // and the words in the search box; the prompt's Save adds the view,
        // selects it and clears the search.
        auto saveViewBtn =
            button(ctx, mk(strip.ent(), 5),
                   ComponentConfig{}
                       .with_label(" ")
                       .with_size(ComponentSize{pixels(28), pixels(28)})
                       .with_transparent_bg()
                       .with_custom_hover_bg(
                           theme::hover_over(theme::chrome::sidebar()))
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_click_activation(ClickActivationMode::Press)
                       .with_skip_tabbing(true)
                       .with_roundness(0.3f)
                       .with_on_draw_fg(
                           hanabi::icons::draw_fg("plus", "+", tint, 14.0f))
                       .with_debug_name("sb_save_view"));
        hanabi::a11y::set_name(saveViewBtn.ent(),
                               "Save the current filter as a view");
        if (saveViewBtn) {
            const auto& store = Settings::get().saved_views();
            const hanabi::views::SavedView& current = store.resolve(
                app.savedViewId.empty()
                    ? std::optional<std::string_view>{}
                    : std::optional<std::string_view>{app.savedViewId});
            app.renameSessionId = model::kSaveViewPrompt;
            app.renameDraft = hanabi::views::derived_name(
                current, app.currentWorkspace, app.searchQuery);
            app.renameError.clear();
            app.renameOpen = true;
        }
        auto subagentsBtn =
            button(ctx, mk(strip.ent(), 3),
                   ComponentConfig{}
                       .with_label(" ")
                       .with_size(ComponentSize{pixels(28), pixels(28)})
                       .with_custom_background(app.subagentSidebarOpen
                                                   ? theme::selected_bg()
                                                   : theme::chrome::sidebar())
                       .with_custom_hover_bg(
                           theme::hover_over(theme::chrome::sidebar()))
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_click_activation(ClickActivationMode::Press)
                       .with_skip_tabbing(true)
                       .with_roundness(0.3f)
                       .with_on_draw_fg(
                           hanabi::icons::draw_fg("brand", "*", tint, 15.0f))
                       .with_debug_name("sb_subagents_toggle"));
        hanabi::a11y::set_name(subagentsBtn.ent(),
                               "Show sessions spawned by another session");
        if (subagentsBtn) {
            app.subagentSidebarOpen = !app.subagentSidebarOpen;
            Settings::get().set_subagent_sidebar_open(app.subagentSidebarOpen);
            app.requestSubagentRefresh = app.subagentSidebarOpen;
            // The catalog stays when the mode closes: the children folded
            // under their parents in the main list read it too.
        }
        // Panel toggle: the collapse affordance the removed brand row carried.
        auto collapseBtn = button(
            ctx, mk(strip.ent(), 4),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(28), pixels(28)})
                .with_transparent_bg()
                .with_custom_hover_bg(
                    theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_skip_tabbing(true)
                .with_roundness(0.3f)
                // panel_left, at 17: the reference's toggle is SF
                // `sidebar.leading`, a panel outline with its leading column
                // filled -- not the arrowed bracket `sidebar_close` draws. It
                // spans x255..270, which is 16px of ink.
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "panel_left", "\xc2\xab", tint, 17.0f))
                .with_debug_name("sb_collapse"));
        hanabi::a11y::set_name(collapseBtn.ent(), "Collapse the sidebar");
        if (collapseBtn) {
            layout.sidebarCollapsed = !layout.sidebarCollapsed;
            Settings::get().set_sidebar_collapsed(layout.sidebarCollapsed);
        }
    }

    // ---- footer ----
    // Version string left, three small actions right, over a 1px rule. Drawn
    // ABSOLUTELY at the sidebar's bottom rather than as the column's last
    // child: the scroll panel above it is sized in pixels, and a flow child
    // after it would be pushed off the bottom by a single px of rounding.
    //
    // The footer's BLIT ink stays `text_faint`, and that is a MEASURED
    // decision rather than the absence of one. Its TEXT does not -- see the
    // version label below.
    //
    // Puffin gives the version label and all three glyph buttons one token
    // (`SidebarColumn.sidebarFooter` -> `PuffinTheme.Chrome.mutedText`), and on
    // the navi theme the reference was shot in that token is (140,140,166)
    // (`Models.swift:593`; navi is `defaultValue` and its headerBg is the
    // (23,23,35) the frame paints). hanabi's nearest token is `text_secondary`
    // (142,142,154), two units off in luminance -- so the obvious move is to
    // use it for the lot, and it makes the footer WORSE: 4.08% -> 4.58%.
    //
    // The reason is that a colour constant is not what lands on screen. Over
    // this footer's ink the reference's mean (pixel - background) is 54.8 and
    // its brightest sample is 119 above background; hanabi's sprite blits
    // reach full coverage, so setting (142,142,154) puts hanabi's brightest at
    // 139 -- overshooting the reference by more than `text_faint` (100,100,112)
    // undershoots it. Puffin's 9pt/10pt SF Symbols never get to their own
    // colour; hanabi's blits do.
    //
    // Swept analytically across the whole plausible range (recolouring the ink
    // by its recovered per-pixel coverage, which is exact for a blend), the
    // BEST single colour available scores 4.32% against text_faint's 4.44% in
    // the same harness -- 0.11 points for the whole axis, because what
    // actually costs is that two of the three glyphs are different ICONS (see
    // REFERENCE.md, "The sidebar footer's three buttons").
    //
    // `feat/vis-footer` re-ran that sweep PER ELEMENT, which is the part the
    // average hid. The blits are monotonically worse at every ink above
    // text_faint -- including the gear, the one glyph whose shape matches, so
    // this is a real property of a blit and not the two mismatched icons
    // hiding a colour gap:
    //
    //     ink                       plus  search  gear
    //     text_faint  (100,100,112)   76      77    37
    //     mutedText   (140,140,166)   79      84    68
    //
    // The 11px TEXT runs the other way and gets its own constant, one line
    // per element, which is the smart-view row's two-ink rule arriving in this
    // band. An eleventh palette token to buy a tenth of a point is still not a
    // trade; two existing tokens for two different kinds of ink is.

    // Test-only (HANABI_FOCUS_AUDIT=1): name the widget wearing the ring.
    //
    // "Does the ring appear" and "does the ring MOVE" are different questions,
    // and the second is the one Tab exists for — process_tabbing was
    // unreachable for want of a WidgetNext binding, so the ring used to sit on
    // whatever try_to_grab parked focus on at startup and never leave.
    //
    // The focusable thing is the row CONTAINER and the container holds no text
    // of its own; the label is a child. So this reports the first labelled
    // descendant, which is also the only answer with a meaning outside the
    // widget tree — it is what a screen reader would announce. Not the entity
    // id, which is allocation order, and not the debug name, which is
    // "smart_item" for every row in the list.
    static std::string focus_target_text(afterhours::EntityID id) {
        const auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
        if (!opt.valid()) return "";
        const Entity& e = opt.asE();
        if (e.has<afterhours::ui::HasLabel>()) {
            const std::string& text =
                e.get<afterhours::ui::HasLabel>().label;
            // Non-BLANK, not non-empty: a row's first labelled child is its
            // glyph slot, whose label is a single space, and taking that as
            // the answer reported every row as " ".
            if (text.find_first_not_of(" \t") != std::string::npos)
                return " " + text;
        }
        if (!e.has<afterhours::ui::UIComponent>()) return "";
        for (afterhours::EntityID child :
             e.get<afterhours::ui::UIComponent>().children) {
            const std::string found = focus_target_text(child);
            if (!found.empty()) return found;
        }
        return "";
    }

    // "Update ready" (the reference's 0.8.9 update strip; puffin_gaps.md
    // D44): one line above the footer while a newer build sits on disk, with
    // Restart (quits and opens the new build) and Later (hides it for THAT
    // build; a newer one shows again). Single line, no icon.
    static constexpr float kUpdateStripH = 28.0f;
    static float update_strip_h(const AppComponent& app) {
        return app.updatePending ? kUpdateStripH : 0.0f;
    }
    void render_update_strip(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                             const LayoutComponent::Rect& r) {
        if (!app.updatePending) return;
        const float top = r.height - kSbFooterH - kUpdateStripH;
        auto strip = div(ctx, mk(parent, 14),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(kUpdateStripH)})
                .with_absolute_position()
                .with_translate(0.0f, top)
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_custom_background(theme::chrome::sidebar())
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("sb_update_ready"));
        div(ctx, mk(strip.ent(), 1),
            ComponentConfig{}
                .with_label("Update ready")
                .with_size(ComponentSize{pixels(std::max(60.0f, r.width - 132.0f)),
                                         pixels(kUpdateStripH)})
                .with_margin(Margin{.left = pixels(footer_status::kFooterPadX)})
                .with_transparent_bg()
                .with_custom_text_color(theme::accent())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("sb_update_ready_label"));
        const auto text_button = [&](int id, const char* label, float w, const char* dbg) {
            return static_cast<bool>(button(ctx, mk(strip.ent(), id),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(w), pixels(22)})
                    .with_margin(Margin{.right = pixels(4)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_corner_radius(4.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_render_layer(2)
                    .with_debug_name(dbg)));
        };
        if (text_button(2, "Restart", 62.0f, "sb_update_restart")) {
            app.updateRestartRequested = true;
#if !defined(AFTER_HOURS_ENABLE_E2E_TESTING)
            if (hanabi::update_ready::relaunch_after_exit(app.updateWatch.path))
                afterhours::graphics::request_quit();
            else
                app.raise_toast("Could not restart Hanabi; quit and open it again.", std::string(),
                                AppComponent::ToastUndo::None);
#endif
        }
        if (text_button(3, "Later", 50.0f, "sb_update_later")) {
            app.updateWatch.dismissed = app.updateWatch.pending_id;
            app.updatePending = false;
        }
    }

    void render_footer(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, const LayoutComponent::Rect& r) {
        const bool viewsOpen = app.collapsedFolders.count(kViewsKey) == 0;
        if (!footer_status::footer_fits(r.height, kSbFooterH,
                                        scroll_top_offset(viewsOpen)))
            return;
        render_update_strip(ctx, parent, app, r);
        const float top = r.height - kSbFooterH;
        // Test-only (HANABI_FOCUS_AUDIT=1): whether afterhours will paint a
        // focus ring this frame, read off the thickness the renderer itself
        // uses, and which widget wears it. See test_hooks.h.
        std::string version = std::string("v") + hanabi::kVersion;
        if (hanabi::test_hooks::focus_audit()) {
            version += ctx.theme.focus_ring_thickness > 0.0f ? "  ring on"
                                                             : "  ring off";
            version += focus_target_text(ctx.visual_focus_id);
        }
        div(ctx, mk(parent, 11),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(r.width), pixels(1)})
                .with_absolute_position()
                .with_translate(0.0f, top)
                .with_custom_background(theme::chrome::divider())
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("sb_footer_rule"));
        div(ctx, mk(parent, 12),
            ComponentConfig{}
                .with_label(version)
                .with_size(ComponentSize{
                    pixels(hanabi::test_hooks::focus_audit() ? 200.0f : 90.0f),
                    pixels(kSbFooterH - 1.0f)})
                .with_absolute_position()
                .with_translate(
                    footer_status::label_box_x(footer_status::kFooterPadX),
                    top + 1.0f)
                .with_transparent_bg()
                // `text_secondary`, where the three glyph buttons below stay
                // on `text_faint` -- one band, two inks, for the reason the
                // smart-view row already has two (REFERENCE.md, "hanabi paints
                // an icon and the label beside it in TWO colours"). Puffin
                // hands `Chrome.mutedText` to the label and all three buttons
                // alike, and hanabi cannot: a sprite blit reaches its colour
                // and 11px text does not.
                //
                // Measured on the reference by (pixel - background), the only
                // coverage-independent read: its version label's mean ink is
                // 54.9 above the (23,23,35) it sits on, and hanabi's at
                // `text_faint` was 37.2 -- 68% of it, and visibly the dimmer
                // of the two side by side. 1.476x of text_faint's own
                // (77,77,77) delta is (114,114,125); `text_secondary` lands
                // (119,119,119), inside six levels on every channel, and it
                // follows the light theme where a hardcoded constant would
                // not. `feat/vis-tabs3` swept this axis and got a NEGATIVE
                // result, correctly, by moving the whole band at once: the
                // blits overshoot by more than the label undershoots, so one
                // constant for both is worse than either alone.
                //
                // It costs and buys exactly ZERO structural points: this rect
                // is declared in `compare.py` ("sidebar footer version
                // string", v0.5.5 against v0.1.0), so no harness can see it.
                // It is here because the reference says so and the eye can,
                // which is the only warrant a masked rectangle can have.
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_render_layer(2)
                .with_debug_name("sb_version"));

        // Three actions on the reference's own 24px pitch, centred on the
        // measured x = 210 / 234 / 258, in 22px boxes.
        //
        // The pitch is 24 and the checkout says 20: `FooterMetrics.buttonWidth`
        // in ~/kt-ng2w-puffin is 20 (with a comment saying it "was 26"), while
        // the frozen frame's three glyphs sit on x205..215, x230..238 and
        // x253..263 -- centres 210/234/258, which only a 24px slot in a
        // 10px-padded 280px column produces. The checkout is v0.5.2 and the
        // reference is v0.5.5; the PNG wins on constants.
        //
        // `px` is per icon because SF Symbols and Lucide normalise a glyph
        // differently: SF sizes optically, so the reference's three footer
        // glyphs measure 11x11, 9x12 and 11x12 and read as one size, while
        // Lucide sizes by its 24-unit box, so one nominal size here draws
        // `plus` and `search` at 12x12 and `gear` at 10x12 -- the gear carries
        // more internal padding than the other two and comes out visibly
        // smaller in the same cluster. 14 puts it at 12x12, level with its
        // neighbours and against the reference's 11x12.
        //
        // Only the gear is measured against a counterpart, and deliberately:
        // it is the one pair that means the same thing. hanabi's `plus` and
        // `search` face `info.circle` and `ant` (REFERENCE.md, "The sidebar
        // footer's three buttons"), and sizing one icon set's glyph to a
        // different icon set's box is measuring the fixture -- the same claim
        // `feat/vis-tabs3` declined to make about the tab strip's `+`.
        // Each carries an accessible NAME and stays in the tab order. All
        // three were skip_tabbing with no name, so the sidebar's own New
        // Thread button -- one of the surface's entry points -- could not be
        // reached from the keyboard at all, while the tab strip's identical +
        // could. An entry point a keyboard user cannot reach is not an entry
        // point.
        struct FootBtn {
            const char* icon;
            const char* fallback;
            const char* name;
            const char* a11y;
            int id;
            float px;
        };
        // The names are the ACTION, deliberately not the surface's own title:
        // an accessible name is registered as visible text for the scripted
        // matcher, so "Command palette" here would make two scripts' "the
        // palette is closed" assertions unfalsifiable.
        const FootBtn btns[3] = {
            {"plus", "+", "sb_new", "New conversation", 13, 13.0f},
            {"search", "\xf0\x9f\x94\x8d", "sb_palette", "Open the command palette",
             14, 13.0f},
            {"gear", "\xe2\x9a\x99", "sb_settings_footer", "Open settings", 15,
             14.0f},
        };
        for (int k = 0; k < 3; ++k) {
            const float cx = r.width - 78.0f + 28.0f * static_cast<float>(k);
            // The target is the band's full height; the hover CHIP is drawn
            // 2 pt inside it on both axes, the reference's
            // hoverHighlight(inset: 2, vertical: 2, cornerRadius: 4). One
            // widget paints its hover at its own rect (afterhours_gaps.md
            // #111), so the chip is drawn here off last frame's hover.
            const auto ep = mk(parent, btns[k].id);
            const bool hovered = ctx.was_hot(ep.first.get().id) || ctx.is_hot(ep.first.get().id) ||
                                 hanabi::test_hooks::force_hover(std::string("footer:") + btns[k].name);
            const theme::Color chip = theme::hover_over(theme::chrome::sidebar());
            auto hit = button(ctx, ep,
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{
                        pixels(hanabi::control::kComfortableHitTarget),
                        pixels(hanabi::control::kComfortableHitTarget)})
                    .with_absolute_position()
                    .with_translate(cx - 14.0f, top)
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::Color{0, 0, 0, 0})
                    .with_on_draw_bg([hovered, chip](RectangleType rr) {
                        if (!hovered) return;
                        constexpr float kInset = 2.0f, kCorner = 4.0f;
                        const RectangleType c{rr.x + kInset, rr.y + kInset,
                                              rr.width - 2.0f * kInset,
                                              rr.height - 2.0f * kInset};
                        afterhours::draw_rectangle_rounded(
                            c, kCorner / (0.5f * std::min(c.width, c.height)), 6, chip);
                    })
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.3f)
                    .with_render_layer(2)
                    .with_on_draw_fg(hanabi::icons::draw_fg(
                        btns[k].icon, btns[k].fallback, theme::text_faint(),
                        btns[k].px))
                    .with_debug_name(btns[k].name));
            hanabi::a11y::set_name(hit.ent(), btns[k].a11y);
            if (!hit) continue;
            if (k == 0) app.requestNewThread = true;
            else if (k == 1) app.paletteOpen = true;
            else {
                if (std::getenv("HANABI_DUMP"))
                    std::fprintf(stderr, "settings reopen: footer gear\n");
                app.requestOpenTab =
                    model::surface_tab_id(model::Surface::Settings);
                app.requestOpenTabKeep = true;
            }
        }

        // The live cluster — activity light + session count — where hanabi's
        // deleted bottom strip's information now lives. sidebar_footer_status.h.
        footer_status::render(ctx, parent, app, r.width, top + 1.0f,
                              kSbFooterH - 1.0f);
    }

    // The single hairline parting the sidebar from the main pane.
    //
    // On the reference it is ONE pixel at x=279 running the full window height
    // — over the tab strip above and over the footer below, not just beside the
    // list — and it is the LAST column of the 280-wide sidebar rather than a
    // column carved out between the two panes (the main pane still starts at
    // x=280). afterhours has no border-right that can outlive its own panel's
    // clip rect, and LayoutComponent's rects are consumed by four systems, so a
    // 1px-wide absolutely-positioned div on its own render layer is the way to
    // get one continuous rule instead of three segments that have to agree.
    void render_rail_divider(UIContext<InputAction>& ctx, Entity& uiRoot,
                             LayoutComponent& layout) {
        const float h =
            hanabi::viewport::height();
        const float x = layout.sidebar.x + layout.sidebar.width - 1.0f;
        div(ctx, mk(uiRoot, 1900),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(1), pixels(h)})
                .with_absolute_position()
                .with_translate(x, 0.0f)
                .with_custom_background(theme::chrome::divider())
                .with_roundness(0.0f)
                // Above the status bar (5) and the tab strip (6) so the rule is
                // unbroken top to bottom; below the row menu (kMenuLayer).
                .with_render_layer(7)
                .with_debug_name("sidebar_rail_divider"));
    }

    static ComponentConfig icon_btn(const std::string& label) {
        return ComponentConfig{}
            .with_label(label)
            .with_size(ComponentSize{pixels(26), pixels(26)})
            .with_custom_background(theme::chrome::sidebar())
            .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(FontSize::Medium)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.3f);
    }

    // Sprite-icon button: a consistent 28x28 chrome button (equal hit-box for
    // every title-bar action) that blits the Lucide atlas sprite `name`
    // (tinted) via on_draw_fg, keeping the widget label empty. `fallback_glyph`
    // is the legacy unicode text drawn only if the atlas fails to load. Routed
    // through icons::draw_fg so a future icon-source swap is localized.
    static ComponentConfig icon_btn_sprite(const std::string& name,
                                           const std::string& fallback_glyph) {
        return ComponentConfig{}
            .with_label(" ")
            .with_size(ComponentSize{pixels(28), pixels(28)})
            .with_custom_background(theme::chrome::sidebar())
            .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.3f)
            .with_on_draw_fg(hanabi::icons::draw_fg(
                name, fallback_glyph, theme::text_secondary(), 16.0f));
    }

    // ---- search (unfolded only) ----
    // Measured: the field is x=9..248 (240 wide, 26 tall) at y=270..295, with a
    // filter icon OUTSIDE it whose glyph sits at x=260..273. The field is an
    // OUTLINE on the window colour, not a filled pill — Puffin fills almost
    // nothing (see PUFFIN_SPEC).
    //
    // afterhours has NO flex-grow (afterhours_gaps.md #18): a percent(1.0f)
    // child means 100% of the PARENT width, so a percent text field next to
    // fixed siblings overflows the row every frame. Every column here is
    // therefore sized in PIXELS off panelW.
    void render_bulk_bar(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app, float panelW) {
        namespace bulk = hanabi::bulk;
        auto& b = app.bulk;
        const int actionable = static_cast<int>(bulk::actionable(b.selected, app.bulkVisibleOrderShown).size());
        const bulk::Tally t = bulk::tally(b.outcomes, b.selected);
        const bool needsRecheck = !bulk::unresolved(b.outcomes, b.selected).empty();
        const bool canAct = actionable > 0 && !bulk::blocks_actions(b.phase, b.outcomes, b.selected);
        const std::string label = bulk::label(static_cast<int>(b.selected.size()), t, b.phase);
        const std::string detail = bulk::detail(static_cast<int>(b.selected.size()), t, b.phase);
        auto wrap = div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbSearchH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{
                    .top = pixels(kSbSearchH - kSbFieldH - 1.0f),
                    .right = pixels(kSbInset),
                    .bottom = pixels(0),
                    .left = pixels(kSbInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("bulk_bar"));
        const float iconW = 22.0f;
        const float cancelW = 50.0f;
        const float recheckW = 78.0f;
        const float gap = 4.0f;
        const float inner = std::max(60.0f, panelW - 2.0f * kSbInset);
        const float verbsW = needsRecheck ? recheckW : 4.0f * (iconW + gap);
        const float labelW = std::max(30.0f, inner - verbsW - cancelW - gap);
        const theme::Color labelInk = t.unknown > 0 && b.phase == bulk::Phase::Idle ? theme::attention_badge()
                                      : t.failed > 0 && b.phase == bulk::Phase::Idle ? theme::status_blocked()
                                                                                       : theme::text_primary();
        auto lbl = div(ctx, mk(wrap.ent(), 1),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(labelW), pixels(kSbFieldH)})
                .with_transparent_bg()
                .with_custom_text_color(labelInk)
                .with_font_size(theme::type::SM)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("bulk_count"));
        hanabi::a11y::set_name(lbl.ent(), detail);
        const auto verb = [&](int slot, const char* dbg, const std::string& name, bulk::Action a,
                              auto&& drawGlyph) {
            auto btn = button(ctx, mk(wrap.ent(), slot),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(iconW), pixels(kSbFieldH)})
                    .with_margin(Margin{.left = pixels(gap)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_skip_tabbing(true)
                    .with_roundness(0.3f)
                    .with_disabled(!canAct)
                    .with_on_draw_fg([fg = canAct ? theme::text_primary() : theme::text_faint(),
                                      drawGlyph](RectangleType r) { drawGlyph(r, fg); })
                    .with_debug_name(dbg));
            hanabi::a11y::set_name(btn.ent(), name);
            if (btn && canAct) {
                if (a.kind == bulk::Action::Kind::Move) {
                    const auto r = btn.ent().template get<afterhours::ui::UIComponent>().rect();
                    b.moveMenuOpen = true;
                    app.open_view_menu(kBulkMoveMenuId, r.x, r.y + r.height + 2.0f);
                } else {
                    b.request = a;
                }
            }
        };
        if (needsRecheck) {
            auto again = button(ctx, mk(wrap.ent(), 2),
                ComponentConfig{}
                    .with_label("Check again")
                    .with_size(ComponentSize{pixels(recheckW), pixels(kSbFieldH)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::accent())
                    .with_font_size(theme::type::SM)
                    .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_skip_tabbing(true)
                    .with_roundness(0.3f)
                    .with_disabled(b.phase != bulk::Phase::Idle)
                    .with_debug_name("bulk_recheck"));
            hanabi::a11y::set_name(again.ent(), "Read the state again before anything is retried");
            if (again && b.phase == bulk::Phase::Idle) b.requestRecheck = true;
        } else {
            verb(2, "bulk_archive", bulk::archive_hint(actionable), bulk::Action::archive(),
                 [](RectangleType r, theme::Color fg) {
                     hanabi::icons::draw_at("archive", r.x + r.width * 0.5f, r.y + r.height * 0.5f, 14.0f, fg);
                 });
            verb(3, "bulk_move", bulk::verb(bulk::Action::move("")), bulk::Action::move(""),
                 [](RectangleType r, theme::Color fg) {
                     hanabi::icons::draw_at("folder_grid", r.x + r.width * 0.5f, r.y + r.height * 0.5f, 14.0f, fg);
                 });
            verb(5, "bulk_read", bulk::verb(bulk::Action::mark_read()), bulk::Action::mark_read(),
                 [](RectangleType r, theme::Color fg) { hanabi::glyph::envelope(r, fg, true); });
            verb(6, "bulk_unread", bulk::verb(bulk::Action::mark_unread()), bulk::Action::mark_unread(),
                 [](RectangleType r, theme::Color fg) { hanabi::glyph::envelope(r, fg, false); });
        }
        auto cancel = button(ctx, mk(wrap.ent(), 7),
            ComponentConfig{}
                .with_label("Cancel")
                .with_size(ComponentSize{pixels(cancelW), pixels(kSbFieldH)})
                .with_margin(Margin{.left = pixels(gap)})
                .with_transparent_bg()
                .with_custom_text_color(theme::accent())
                .with_font_size(theme::type::SM)
                .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_skip_tabbing(true)
                .with_roundness(0.3f)
                .with_debug_name("bulk_cancel"));
        hanabi::a11y::set_name(cancel.ent(), "Leave selection mode (Escape)");
        if (cancel) {
            b.requestEnd = true;
            b.endReason = "cancel";
        }
    }

    void render_bulk_move_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
        std::vector<hanabi::surface::MenuItem> items;
        {
            hanabi::surface::MenuItem none{"None", "bulk_move_none", false, false};
            none.action_id = "folder:none";
            items.push_back(std::move(none));
        }
        if (!app.webFolders.folders.empty()) {
            items.push_back(hanabi::surface::MenuItem::divider("bulk_move_rule"));
            for (const auto& f : app.webFolders.folders) {
                hanabi::surface::MenuItem leaf{f.name, "bulk_move_" + f.id, false, false};
                leaf.action_id = "folder:" + f.id;
                items.push_back(std::move(leaf));
            }
        }
        hanabi::surface::MenuMetrics metrics;
        metrics.width = hanabi::surface::kContextMenuW;
        const std::string scope = "bulk-move";
        hanabi::surface::MenuResult result;
        std::string pickedAction;
        if (!app.rowMenuNativeTried) {
            app.rowMenuNativeTried = true;
            app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
            hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "bulk_move_menu", items, app.rowMenuX,
                                              app.rowMenuY, static_cast<long long>(ctx.focus_id));
        }
        if (app.nativeRowMenu.open()) {
            (void)menu_keys_for(app);
            result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8893, "bulk_move_menu", app.nativeRowMenu,
                                                        scope);
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = app.nativeRowMenu.action_of(result.activated);
        } else {
            result = hanabi::surface::context_menu(ctx, uiRoot, 8893, metrics, app.rowMenuX, app.rowMenuY,
                                                   "MOVE TO FOLDER", "bulk_move_menu", items, app.menuCursor,
                                                   menu_keys_for(app), hanabi::surface::kContextMenuLayer,
                                                   std::string_view());
            if (result.activated != hanabi::surface::kNoMenuRow)
                pickedAction = items[result.activated].action_id;
        }
        if (result.activated != hanabi::surface::kNoMenuRow) {
            if (pickedAction.rfind("folder:", 0) == 0) {
                const std::string fid = pickedAction.substr(7);
                app.bulk.request = hanabi::bulk::Action::move(fid == "none" ? std::string() : fid);
            }
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.bulk.moveMenuOpen = false;
            app.close_row_menu();
            return;
        }
        if (result.dismissed || result.cancelled) {
            if (!app.nativeRowMenu.open())
                hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                          result.activated_entity);
            app.bulk.moveMenuOpen = false;
            app.close_row_menu();
        }
    }

    void render_search(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app, float panelW) {
        // Wrap in a full-width padded row so the search field itself never
        // extends past the sidebar (margins on a percent(1.0) child overflow).
        auto wrap = div(ctx, mk(parent, 4),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbSearchH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                // -1: the pill lands on the reference's y270 rather than 271.
                // Taken off the wrap's own top padding rather than off
                // kSbSearchH, which also sets where the session list starts --
                // twenty rows are not worth one.
                .with_padding(Padding{
                    .top = pixels(kSbSearchH - kSbFieldH - 1.0f),
                    .right = pixels(kSbInset),
                    .bottom = pixels(0),
                    .left = pixels(kSbInset)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_search_wrap"));
        // Search field: a row-flex pill holding a magnifier sprite slot + an
        // editable text_input. HOVER + FOCUS states (Gabe: "you still didnt
        // address the hover state for the input for search"): the pill lifts on
        // hover (hover_over wash) and shows a focus RING (accent border) while
        // the text_input is focused. Both are read from the PREVIOUS frame's
        // context state (ids are stable across frames via mk()), since in
        // immediate mode the pill div is emitted before its input child.
        static afterhours::EntityID s_searchFieldId =
            std::numeric_limits<afterhours::EntityID>::max();
        static afterhours::EntityID s_searchInputId =
            std::numeric_limits<afterhours::EntityID>::max();
        const bool searchHot =
            s_searchFieldId !=
                std::numeric_limits<afterhours::EntityID>::max() &&
            (ctx.is_hot(s_searchFieldId) || ctx.was_hot(s_searchFieldId) ||
             (s_searchInputId !=
                  std::numeric_limits<afterhours::EntityID>::max() &&
              ctx.is_hot(s_searchInputId)));
        const bool searchFocused =
            s_searchInputId !=
                std::numeric_limits<afterhours::EntityID>::max() &&
            ctx.has_focus(s_searchInputId);
        const bool hidingAuto = app.collapsedFolders.count(kHideAutoKey) > 0;
        // Fill: MEASURED off the reference at (36,36,48) — a step above the
        // window colour, i.e. this one IS a filled control. (The composer's
        // input and chips are outlines on the window colour; the sidebar's
        // search field is not. Sampled at ref/01_home.png y=272, x=9..248.)
        //
        // Border: the accent focus-ring when focused, and OTHERWISE THE FILL'S
        // OWN COLOUR, which is how you say "no border" to a config that has
        // already declared one. The reference has no ring at rest, and
        // afterhours has no with_no_border() / conditional-property escape on
        // the builder chain; a transparent border colour is not an option
        // either, because the rect fill cannot alpha-blend (gap #13) and would
        // render it as an opaque black outline.
        theme::Color fieldFill =
            searchHot ? theme::hover_over(theme::chrome::raised())
                      : theme::chrome::raised();
        theme::Color fieldBorder =
            searchFocused ? theme::focus_ring() : fieldFill;
        // Field width in pixels: the wrap's content box minus the filter
        // button that follows it (gap #18 again — the field cannot simply
        // take "the rest").
        // The pill runs x8..249 in the reference and the filter affordance
        // sits OUTSIDE it, glyph on x259..274. So: the pill, then a 5px gap,
        // then the filter's 24px box hard against the sidebar's right edge --
        // which is what centres its glyph on the reference's 266.5.
        float fieldW = panelW - 2.0f * kSbInset;
        if (fieldW < 60.0f) fieldW = 60.0f;
        auto field = div(ctx, mk(wrap.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(fieldW), pixels(kSbFieldH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(3), .right = pixels(4),
                                      .bottom = pixels(3), .left = pixels(4)})
                .with_custom_background(fieldFill)
                .with_custom_hover_bg(theme::hover_over(theme::chrome::raised()))
                .with_border(fieldBorder,
                             pixels(searchFocused ? 1.5f : 1.0f))
                .with_corner_radius(theme::chrome::RADIUS)
                .with_debug_name("sb_search"));
        s_searchFieldId = field.ent().id;
        spacer_x(ctx, field.ent(), 9, 6.0f);
        div(ctx, mk(field.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                // The magnifier's slot is 7 wide with a 6px spacer in front of
                // it, and the two numbers are locked together: the glyph is
                // centred in its slot and the hint follows the slot in flow,
                // so the only way to move the glyph WITHOUT moving the hint is
                // to trade spacer for slot at a constant sum. 6 + 7 == the 13
                // that puts the hint on the reference's x=33, and it centres
                // the glyph on 21.5 where a bare 13 centred it on 18.5. The
                // glyph is 11px in a 7px box, which overhangs by 2 each side --
                // on_draw_fg paints into the widget rect and is not clipped to
                // it.
                .with_size(ComponentSize{pixels(7), pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                // 11px, not 13: the reference's magnifier is 10px wide
                // (x 17..26) where hanabi's was 12.
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "search", "\xf0\x9f\x94\x8d", theme::text_faint(), 12.0f,
                    -1.0f))
                .with_debug_name("sb_search_icon"));

        // Editable field bound to app.searchQuery. text_input() reads/writes
        // the std::string reference and drains typed chars while focused
        // (click to focus). The pill around it owns the chrome and the field
        // paints nothing -- upstream honours the with_transparent_bg() below
        // -- so the field just FILLS the pill's remaining width. In PIXELS, not
        // percent(1.0): afterhours has no flex-grow, so a percent child in a
        // NoWrap row overflows past its fixed siblings. Compute the width as
        // the field's inner content box minus the reserved icon (and clear-×,
        // when a query is present) slots. Content box = panelW − wrap pad
        // (10+10) − field pad (8+8) = panelW − 36. Reserve 20 per fixed slot
        // (18px glyph + ~2px the flex layout leaves before the next child) so
        // the field's right edge never crosses the pill. Clamp to a sane min
        // so a narrow sidebar never yields a negative/zero width.
        bool hasQuery = !app.searchQuery.empty();
        const float kSearchSlot = 20.0f;  // per fixed sibling (icon / clear-×)
        float searchInner = fieldW - 8.0f;
        float searchTextW =
            searchInner - kSearchSlot - hanabi::control::kComfortableHitTarget;
        if (hasQuery) searchTextW -= kSearchSlot;
        // Clamp so the text field never exceeds the pill's inner box (else the
        // NoWrap search row overflows + churns solve_violations). Prefer 40px,
        // but if the field is genuinely tiny (a sub-usable sidebar width), fall
        // back to the actual remaining width so it still can't overflow.
        if (searchTextW < 40.0f)
            searchTextW = std::max(12.0f, searchInner - kSearchSlot - 24.0f -
                                              (hasQuery ? kSearchSlot : 0.0f));
        auto sbSearchEp = mk(field.ent(), 2);
        if (sbSearchEp.first.get().has<afterhours::text_input::HasTextInputState>())
            edit_actions::apply_pending(static_cast<int>(sbSearchEp.first.get().id),
                                        sbSearchEp.first.get().get<afterhours::text_input::HasTextInputState>(),
                                        app.searchQuery, edit_actions::app_clipboard());
        auto searchRes = afterhours::text_input::text_input(
            ctx, sbSearchEp, app.searchQuery,
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(searchTextW),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_transparent_bg()
                .with_custom_text_color(hasQuery ? theme::text_primary()
                                                 : theme::text_secondary())
                .with_font_size(search_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                // "Search", not "Search conversations": the reference's own
                // copy, and the shorter one -- the field is already inside a
                // sidebar of conversations.
                .with_placeholder("Search")
                .with_debug_name("sb_search_text"));
        s_searchInputId = searchRes.ent().id;
        // The rail's search glyph opened the sidebar to type here.
        if (focusSearchNext_) {
            ctx.set_focus(focusable_field(searchRes.ent()));
            focusSearchNext_ = false;
        }

        // Clear affordance (only when a query is present): an ✕ that empties
        // the query and restores the full tree.
        if (hasQuery) {
            auto clr = button(ctx, mk(field.ent(), 3),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(18), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::LG)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.3f)
                    // Lucide "close" sprite (atlas); \xc3\x97 unicode fallback.
                    .with_on_draw_fg(hanabi::icons::draw_fg(
                        "close", "\xc3\x97", theme::text_faint(), 12.0f))
                    .with_debug_name("sb_search_clear"));
            hanabi::a11y::set_name(clr.ent(), "Clear search");
            if (clr) app.searchQuery.clear();
        }

        // Filter toggle, OUTSIDE the field at the sidebar's right edge (Puffin
        // puts its glyph at x=260..273). hanabi has no filter model, so this
        // drives the one filter the list already implies: automated / cron rows
        // are drawn as quiet metadata, and this hides them outright. The state
        // rides the collapsedFolders sentinel set for the same reason the VIEWS
        // fold does — AppComponent is shared and this is one boolean.
        spacer_x(ctx, field.ent(), 4, 4.0f);
        auto filt = button(ctx, mk(field.ent(), 5),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(28), pixels(28)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_skip_tabbing(true)
                .with_roundness(0.3f)
                // SF Symbols' `line.3.horizontal.decrease`, which is what
                // Puffin actually draws here -- `SidebarColumn.searchRow`
                // names it. hanabi blitted Lucide's `sliders-horizontal`: the
                // same three rules with a knob on each, which is a settings
                // control rather than a filter, and 60% more ink than the
                // reference's (59.6 against 37.2 by coverage). The rules are
                // drawn rather than atlased because Lucide's `list-filter` is
                // not this drawing either -- 18/10/4 against the reference's
                // measured 12/10/7.
                .with_on_draw_fg([fg = hidingAuto ? theme::accent()
                                                  : theme::text_faint()](
                                     RectangleType r) {
                    hanabi::glyph::filter_rules(r, fg, theme::chrome::raised());
                })
                .with_debug_name("sb_search_filter"));
        hanabi::a11y::set_name(filt.ent(), "List options");
        if (filt) {
            const auto r = filt.ent().get<afterhours::ui::UIComponent>().rect();
            app.open_view_menu(kListMenuId, r.x, r.y + r.height + 2.0f);
        }
    }

    // ---- smart views ----
    // Puffin's order, measured: Home, Settings, Blocked, Review, Pinned,
    // Archived, on a 32px pitch starting at y=68. "Settings" is not a view —
    // it opens the settings sheet, which is where the removed brand row's gear
    // went. "Pinned" is the star feature renamed: same flag, same settings key.
    // The view row that reads as selected. hanabi flips app.view to Chat when a
    // thread is open, which leaves the sidebar with NO selection at all — the
    // reference keeps the list you came from lit while its thread is on screen,
    // so the sidebar always says where you are. Sidebar-local: the app's view
    // state is untouched, this only decides which row draws lit.
    SmartView lit_view(const AppComponent& app) {
        if (app.view != SmartView::Chat) lastListView_ = app.view;
        // With the Settings surface up, the Settings ROW is what is lit and
        // no view row is: two lit rows would say the reader is in two
        // places. `Chat` is never a shelf row, so returning it lights none.
        if (app.showSettings) return SmartView::Chat;
        return lastListView_;
    }
    SmartView lastListView_ = SmartView::Home;

    // Group-membership scratch reused sequentially across groups. render_folder
    // consumes it synchronously before the next group recollects it.
    std::vector<const api::SessionSummary*> members_;
    std::unordered_map<std::string, hanabi::sidebar_hysteresis::Memory> hysteresis_;
    // The catch-all split into the reference's two sections. Scratch, reused
    // every frame like members_, so the split costs no allocation.
    std::vector<const api::SessionSummary*> pinnedMembers_;
    std::vector<const api::SessionSummary*> recentMembers_;
    model::SidebarBuckets buckets_;
    // The folded rail (kt-9vy8): its dots, scroll, hover card, and the
    // card's last-sent line.
    std::vector<std::string> railSessions_;
    std::uint64_t railRevision_ = 0;
    bool railShowAuto_ = false;
    bool railHideTitles_ = false;
    rail::Scroll railScroll_;
    float railColTop_ = 0.0f;
    RectangleType railViewRect_{};
    rail::Hover railHover_;
    double railClock_ = 0.0;
    bool focusSearchNext_ = false;
    enum class PeekState { Loading, Found, None };
    std::string railPeekId_;
    std::int64_t railPeekStamp_ = 0;
    PeekState railPeekState_ = PeekState::Loading;
    std::string railPeekText_;
    bool railPeekWanted_ = false;
    std::future<std::optional<api::Session>> railPeekFuture_;
    std::string railPeekFutureId_;
    model::ChildIndex childIndex_;
    std::vector<const api::SessionSummary*> subagentMembers_;
    // The held order of the sub-agent list and what it was computed for.
    struct SubagentOrderKey {
        std::uint64_t revision = ~0ull;
        std::string query;
        std::int64_t bucket = -1;
        bool operator==(const SubagentOrderKey&) const = default;
    };
    SubagentOrderKey subagentOrderKey_;
    std::vector<const api::SessionSummary*> subagentOrdered_;
    model::SubagentParentIndex parentIndex_;
    std::vector<std::string> folderNames_;
    std::map<std::string, int> folderBases_;
    int nextFolderBase_ = 1000000;
    // Buffer for more_key(); see the note there.
    std::string moreKeyScratch_;
    std::string snippetScratch_;
    std::string queryLower_;
    // What the last rendered group drew, and out of how many. Test-only
    // (HANABI_ROW_AUDIT=1) -- read by the label at the foot of the panel.
    int rowsRendered_ = 0;
    int rowsMatched_ = 0;
    int rowsFirst_ = 0;

    void render_smart_views(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, bool folded, float panelW) {
        const SmartView lit = lit_view(app);
        auto container = div(ctx, mk(parent, 3),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                // Folded rail: left inset == the header toggle's, so the icon
                // column is flush-left in one vertical line. Unfolded: rows are
                // FULL-BLEED (Puffin's selected row runs edge to edge), so the
                // inset lives on the row's own padding, not here.
                .with_padding(Padding{.top = pixels(folded ? 0.0f
                                                           : kSbViewsTopPad),
                                      .right = pixels(folded ? 4.0f : 0.0f),
                                      .bottom = pixels(0),
                                      .left = pixels(folded ? kRailIconInset
                                                            : 0.0f)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("smart_views"));

        const ViewCounts counts = view_counts(app);
        const int review = counts.review;
        const int blocked = counts.blocked;

        // Home's count is what is WAITING: the blocked rows plus the ones done
        // and unread. Home itself is a digest, not a filter, so this is the
        // one view whose number is a sum rather than a membership count. That
        // is the reference's rule verbatim -- `SmartView.attentionCounts`
        // returns `[.home: blocked + review, .blocked: blocked, .review:
        // review]` -- and it is why the reference badges Home with 9 over a
        // Blocked of 6 and a Review of 3. This comment described the rule
        // before the row was wired; the row passed -1 and drew nothing.
        smart_item(ctx, container.ent(), 1, "home", "\xe2\x8c\x82", "Home",
                   SmartView::Home, blocked + review, app, folded, panelW, lit);
        // Settings sits between Home and Blocked in Puffin. It is a sheet, not
        // a view, so it carries no count and never reads as selected.
        if (!folded)
            settings_item(ctx, container.ent(), 2, app, panelW);
        // "hand", not "blocked": the atlas' `blocked` is Lucide's ban sign, a
        // circle-slash that reads as "forbidden" rather than "waiting on you".
        // The reference uses SF `hand.raised` (SmartViewSidebar.systemImage),
        // and the atlas now carries Lucide's hand, which is the same drawing.
        smart_item(ctx, container.ent(), 3, "hand", "\xe2\x9b\x94",
                   "Blocked", SmartView::Blocked, blocked, app, folded, panelW,
                   lit);
        // The reference's Review glyph is SF `checkmark.circle` -- the check
        // is INSIDE a ring. The atlas' `review` is a bare check.
        smart_item(ctx, container.ent(), 4, "check_circle", "\xe2\x9c\x93",
                   "Review", SmartView::Review, review, app, folded, panelW,
                   lit);
        // Pinned and Archived carry NO badge, in either client: the badge
        // means "this many things are waiting on you", and a pin is a
        // bookmark, not a queue (`SmartView.showsAttentionBadge` is true for
        // home/blocked/review and false for pinned/archived/settings). Their
        // counts are not computed at all: nothing reads them (see
        // view_counts).
        // A pin, for the view called Pinned. The star sprite stays in the
        // atlas because the per-ROW star affordance still uses it -- Puffin
        // draws the shelf with `pin` and the row action with a star, and the
        // two are different things wearing one glyph here until now.
        smart_item(ctx, container.ent(), 5, "pin", "\xf0\x9f\x93\x8c", "Pinned",
                   SmartView::Starred, -1, app, folded, panelW, lit);
        smart_item(ctx, container.ent(), 6, "archive", "",
                   "Archived", SmartView::Archived, -1, app, folded,
                   panelW, lit);
        // Views the person SAVED from a filter, after the built-ins, in the
        // order they were added -- the reference's shelf (SmartViewSidebar
        // over SavedFilterStore.shelves). Each is a filter over the
        // conversation list; picking one lights it, clears the built-in
        // selection, and the list below narrows to what it keeps.
        int idx = 7;
        for (const hanabi::views::SavedView& v :
             Settings::get().saved_views().shelves()) {
            if (v.builtIn) continue;
            saved_view_item(ctx, container.ent(), idx++, v, app, folded, panelW);
        }
    }

    void saved_view_item(UIContext<InputAction>& ctx, Entity& parent, int idx,
                         const hanabi::views::SavedView& v, AppComponent& app,
                         bool folded, float panelW) {
        const bool active = app.savedViewId == v.id;
        const theme::Color selectedFill =
            theme::chrome::selected_on(theme::chrome::sidebar());
        auto row = div(ctx, mk(parent, 100 + idx),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbViewRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(4),
                                      .right = pixels(kCountRightPad),
                                      .bottom = pixels(5),
                                      .left = pixels(kSbInset)})
                .with_custom_background(active ? selectedFill
                                               : theme::chrome::sidebar())
                .with_custom_hover_bg(active ? selectedFill
                                             : theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.0f)
                .with_debug_name("sb_view_" + v.id));
        hanabi::a11y::set_name(row.ent(),
                               v.name + (active ? ", selected" : ""),
                               hanabi::a11y::Role::Tab);
        // A zero-size marker a script can ask for, the way the Settings row
        // has one: "which shelf row is lit" without reading colours.
        if (active)
            div(ctx, mk(row.ent(), 9),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(0), pixels(0)})
                    .with_transparent_bg()
                    .with_debug_name("sb_view_selected_" + v.id));
        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, row.ent())) {
            app.savedViewId = v.id;
            Settings::get().set_selected_view(v.id);
            // The list is where the filter shows; a saved view is not a pane.
            if (app.view != SmartView::Chat) app.view = SmartView::Home;
        }
        if (right_pressed_in(ctx, app, row.ent()))
            app.open_view_menu(v.id, ctx.mouse.pos.x, ctx.mouse.pos.y);
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(18), pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "sliders", "", active ? theme::text_primary()
                                          : theme::text_secondary(), 14.0f))
                .with_debug_name("sv_icon"));
        if (folded) return;
        spacer_x(ctx, row.ent(), 7, kViewLabelGap);
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(v.name)
                .with_size(ComponentSize{pixels(panelW - kSbInset - 18.0f -
                                                kViewLabelGap - kCountRightPad),
                                         pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(active ? theme::text_primary()
                                               : theme::text_secondary())
                .with_font_size(view_label_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("sv_label"));
    }

    // A view-shaped row that opens the Settings sheet. Same geometry as
    // smart_item so the six rows keep one pitch and one icon column; it keeps
    // the sb_settings name the old header gear had, so anything addressing
    // that control still reaches it.
    void settings_item(UIContext<InputAction>& ctx, Entity& parent, int idx,
                       AppComponent& app, float panelW) {
        // Lit while the Settings surface is what the reader is looking at.
        // The shelf's job is to say where you are, and with Settings open
        // the answer is Settings -- the reference lights this row and dims
        // Home (captured at bffecaf6); hanabi kept Home lit, which said the
        // reader was somewhere they were not.
        const bool active = app.showSettings;
        const theme::Color settingsFill =
            active ? theme::chrome::selected_on(theme::chrome::sidebar())
                   : theme::chrome::sidebar();
        auto row = div(ctx, mk(parent, 100 + idx),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kSbViewRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(4),
                                      .right = pixels(kCountRightPad),
                                      .bottom = pixels(5),
                                      .left = pixels(kSbInset)})
                .with_custom_background(settingsFill)
                .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.0f)
                .with_debug_name("sb_settings"));
        // A marker a script can assert on: the row's NAME stays stable
        // (thirty-five scripts click it), so "is it lit" gets its own
        // zero-width child rather than a second name for the same row.
        if (active)
            div(ctx, mk(row.ent(), 9),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(0), pixels(0)})
                    .with_transparent_bg()
                    .with_debug_name("sb_settings_selected"));
        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, row.ent())) {
            if (std::getenv("HANABI_DUMP")) {
                const auto nm = [](afterhours::EntityID id) {
                    auto opt = afterhours::ui::UICollectionHolder::getEntityForID(id);
                    return opt.valid() && opt.asE().has<afterhours::ui::UIComponentDebug>()
                               ? opt.asE().get<afterhours::ui::UIComponentDebug>().name()
                               : std::string("?");
                };
                const PointerState& ps = pointer_state();
                const auto r = row.ent().get<afterhours::ui::UIComponent>().rect();
                std::fprintf(stderr,
                             "[f%lu] settings reopen: sidebar row id=%d rect=(%.0f,%.0f %.0fx%.0f) "
                             "mouse=(%.0f,%.0f) down=%d pressed=%d released=%d left=%d hot=%d(%s) "
                             "prev_hot=%d(%s) edge_last=%d edge_hot=%d(%s) focus=%lld(%s) "
                             "active=%d\n",
                             ps.frame, row.ent().id, r.x, r.y, r.width, r.height, ctx.mouse.pos.x,
                             ctx.mouse.pos.y, 1, ctx.mouse.just_pressed ? 1 : 0,
                             ctx.mouse.just_released ? 1 : 0, ctx.mouse.left_down ? 1 : 0,
                             ctx.hot_id, nm(ctx.hot_id).c_str(), ctx.prev_hot_id,
                             nm(ctx.prev_hot_id).c_str(), ps.edge_last_frame ? 1 : 0, ps.edge_hot,
                             nm(ps.edge_hot).c_str(), static_cast<long long>(ctx.focus_id),
                             nm(ctx.focus_id).c_str(), ctx.active_id);
            }
            app.requestOpenTab =
                model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        }
        const theme::Color txt = theme::text_secondary();
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(16), pixels(22)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                // kViewIconFg, not `txt`: same split as smart_item's, and
                // for the same reason -- a blit reaches its colour, the label
                // beside it does not.
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "gear", "\xe2\x9a\x99", theme::text_faint(), kViewIconPx, -1.0f))
                .with_debug_name("sv_icon"));
        // Same geometry as smart_item's label, for the same measured reasons:
        // a real spacer rather than an inert padding (gap #85), the reference's
        // 16.8px rather than BODY, and its blue-tinted ink.
        spacer_x(ctx, row.ent(), 7, kViewLabelGap);
        float labelW = panelW - kSbInset - kCountRightPad - 16.0f -
                       kViewLabelGap;
        if (labelW < 20.0f) labelW = 20.0f;
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label("Settings")
                .with_size(ComponentSize{pixels(labelW), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(txt)
                .with_font_size(view_label_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sv_label"));
    }

    void smart_item(UIContext<InputAction>& ctx, Entity& parent, int idx,
                    const std::string& icon_name,
                    const std::string& fallback_glyph,
                    const std::string& label, SmartView view, int count,
                    AppComponent& app, bool folded, float panelW,
                    SmartView lit) {
        // A built-in the reader deleted from the shelf draws no row: the
        // store's removed list is the truth, Restore Default Views the way
        // back. Settings is a surface row, not a view, and is never removed.
        const std::string_view builtInId = built_in_id_of(view);
        if (!builtInId.empty() &&
            Settings::get().saved_views().find(builtInId) == nullptr)
            return;
        // A lit SAVED view means no built-in row is lit -- one place at a time.
        bool active = lit == view && app.savedViewId.empty();
        const theme::Color selectedFill =
            theme::chrome::selected_on(theme::chrome::sidebar());
        auto row = div(ctx, mk(parent, 100 + idx),
            ComponentConfig{}
                // Unfolded: the FILL is shorter than the row's pitch. The
                // reference's selected fill is 29px inside a 32px pitch, so it
                // is sized 29 and the missing 3 are given back as margin --
                // which keeps every later row on the 32px grid while leaving
                // 1px of window colour above the fill and 2px below.
                .with_size(ComponentSize{
                    percent(1.0f),
                    pixels(folded ? 30.0f : kSbViewRowH - kSbViewFillInset)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                // Folded rail: no row left-pad — the container's kRailIconInset
                // already sets the icon column's left edge, and the icon slot
                // (kRailIconSlot, == the header toggle box) makes the centered
                // glyph land on the same vertical line as the toggle above.
                // Unfolded: kSbInset is the ONE left inset the whole sidebar
                // shares, and kCountRightPad puts every count on one right edge.
                // 6/4, not 4/5. The fill lost 3px of height above, and the
                // row's content is centred inside what is left, so the whole
                // row rode up with it. Re-derived by sweep against the
                // reference's own label rows: at 6/4 Blocked lands 142..152
                // and Review 174..184, both exact.
                .with_padding(Padding{.top = pixels(kSvPadTop),
                                      .right = pixels(kBadgeRightPad),
                                      .bottom = pixels(folded ? 4.0f : 4.0f),
                                      .left = pixels(folded ? 0.0f
                                                            : kSbInset)})
                .with_margin(Margin{.top = pixels(kSvFillTop),
                                    .right = pixels(0),
                                    // Whatever the pitch has left under the
                                    // fill once its top margin is taken.
                                    .bottom = pixels(folded
                                                         ? 1.0f
                                                         : kSbViewFillInset -
                                                               kSvFillTop),
                                    .left = pixels(0)})
                .with_custom_background(active ? selectedFill
                                               : theme::chrome::sidebar())
                .with_custom_hover_bg(active ? selectedFill
                                             : theme::hover_over(
                                                   theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                // Puffin's selected row runs the full width -- x0..278, the
                // whole sidebar -- but its corners are ROUNDED, not square:
                // measured, the fill's first row spans x3..276 and its middle
                // x0..278, which is a radius of about 5. The comment that used
                // to sit here claimed square corners and was simply wrong.
                //
                // afterhours takes a FRACTION, not a radius: it resolves to
                // min(w,h) * 0.5 * roundness, so on a 29px-tall fill 5px is
                // 5/14.5. Expressed as that division rather than as 0.34, so
                // it still means 5px if the row height ever changes.
                .with_roundness(folded ? 0.3f
                                       : kSbViewFillRadius /
                                             ((kSbViewRowH - kSbViewFillInset) *
                                              0.5f))
                .with_debug_name("smart_item"));

        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (pointer_click(ctx, row.ent())) {
            app.view = view;
            // A built-in view is what the shelf's five rows ARE; picking one
            // puts any saved view away. (Home's row is the way back from a
            // saved view, as it is from Settings.)
            app.savedViewId.clear();
            Settings::get().set_selected_view("");
        }
        if (!builtInId.empty() && right_pressed_in(ctx, app, row.ent()))
            app.open_view_menu(std::string(builtInId), ctx.mouse.pos.x,
                               ctx.mouse.pos.y);

        // kViewLabelFg, not theme::text_secondary: the reference's inactive
        // view label is blue-tinted, measured by the (pixel - background)
        // ratio rather than by peak pixel. text_secondary is a neutral grey
        // and reads visibly duller beside it.
        // The SELECTED view's label is near-white and slightly violet --
        // (251,250,255), measured over its own fill rather than the window
        // colour. theme::text_primary reads 224 at its peak against the
        // reference's 251. (The reference also draws it semibold; that half is
        // gap #77 and not available to us.)
        theme::Color txt = active ? theme::text_primary() : theme::text_secondary();

        // Folded rail: a smart view whose count > 0 gets a small attention dot
        // at the icon's top-right corner (Blocked = red, others = accent), so
        // the thin rail still signals "something waits here" without labels —
        // matching the mock's rail badge.
        bool railDot = folded && count > 0;
        theme::Color dotColor = (view == SmartView::Blocked)
                                    ? theme::tag_blocked_fg()
                                    : theme::accent();
        // The Blocked view's icon used to be drawn in-app as a warning
        // triangle, because the atlas' `blocked` sprite was Lucide's ban sign
        // -- a circle-slash reading as "forbidden", not "waiting on you" --
        // and a comment here listed the atlas' contents to show nothing better
        // existed. That was true when it was written. The atlas now carries
        // Lucide's `hand`, which is the reference's own glyph, so the override
        // is gone and the row draws its sprite like every other row.
        const bool useAttentionIcon = false;
        const float iconPx = folded ? 18.0f : 16.0f;
        const theme::Color iconInk = active ? theme::accent() : theme::text_faint();
        auto attnColor = iconInk;
        auto iconDraw = hanabi::icons::draw_fg(icon_name, fallback_glyph,
                                               iconInk, kViewIconPx, -1.0f);
        // MM3 (Settings > Appearance > Icons): the shelf rows that mirror the
        // state column wear its faces (ui/mm3_faces.h shelf_face).
        if (hanabi::mm3::Face face; hanabi::status_mark::mm3_on() &&
                                    hanabi::mm3::shelf_face(icon_name.c_str(), &face))
            // Home and Pinned blink calmly (D123182666); the rest are still.
            iconDraw = [face, iconInk](RectangleType r) {
                hanabi::status_mark::draw_shelf_face(face, r.x + r.width * 0.5f, r.y + r.height * 0.5f,
                                                     hanabi::viewport::px(10.0f), iconInk);
            };
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{
                    pixels(folded ? kRailIconSlot : 16.0f), pixels(22)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([iconDraw, attnColor, iconPx,
                                  railDot, dotColor](RectangleType rect) {
                    if (useAttentionIcon)
                        draw_attention_icon(rect, attnColor, iconPx);
                    else
                        iconDraw(rect);
                    if (railDot) {
                        const float cx = rect.x + rect.width * 0.5f + 8.0f;
                        const float cy = rect.y + rect.height * 0.5f - 7.0f;
                        afterhours::draw_circle_v(afterhours::vec2{cx, cy},
                                                  hanabi::viewport::px(3.2f),
                                                  dotColor);
                    }
                })
                .with_debug_name("sv_icon"));

        if (folded) return;

        // Label column: explicit pixel width so the count box that follows is
        // pushed flush to the row's right edge (afterhours has no flex-grow, so
        // a percent label would leave the count packed mid-row, not aligned).
        // Row content = panelW − row pad (kSbInset + kCountRightPad).
        // label = content − icon(16) − the count's own width. Puffin puts the label
        // ink at x=37: kSbInset 9 + icon 16 + a 12px pad on the label = 37.
        //
        // No-overflow (defect: layout-warn spam): if icon+label+count exceed
        // the row content the NoWrap row overflows every frame (warn +
        // solve_violations churn). At narrow widths DROP the count rather than
        // clamp the label into an overflow; the label then takes the full
        // remaining width. Uses a small label floor so we only keep the count
        // while it genuinely fits.
        //
        // The count slot is sized to its OWN text plus kAhTextInset and then
        // left-aligned, not a fixed 30px box that is right-aligned: afterhours
        // insets every alignment by a hardcoded 5px that no caller can reach
        // (afterhours_gaps.md #84), so a right-aligned count can never be
        // flush. A fixed 30px box compounded it -- a one-digit count sat 5px
        // in from a box already wider than the digit needed. Both errors are
        // on the same side, which is why every badge in this sidebar has been
        // landing left of where Puffin draws it.
        const float kSvContent = panelW - kSbInset - kBadgeRightPad;
        const float kSvLabelMin = 30.0f;
        const std::string countText = std::to_string(count);
        // A capsule, not a fixed circle: the reference pads its digits by 5pt
        // each side, so a two-digit count is wider than it is tall and a fixed
        // square would clip it. One digit works out to the measured 17x17.
        float svBadgeW = kBadgeD;
        if (count > 9)
            svBadgeW = std::ceil(theme::text_px(countText.c_str(),
                                                theme::type::SM)) +
                       2.0f * kBadgePadX;
        bool svShowCount =
            count > 0 && (kSvContent - 16.0f - kSvLabelMin) >= svBadgeW;
        float svLabelW = kSvContent - 16.0f - kViewLabelGap -
                         (svShowCount ? svBadgeW : 0.0f);
        if (svLabelW < 16.0f) svLabelW = 16.0f;
        if (!folded) spacer_x(ctx, row.ent(), 7, kViewLabelGap);
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(svLabelW), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(txt)
                .with_font_size(view_label_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("sv_label"));

        if (svShowCount) {
            // ONE colour for every shelf row's count, not one per view: the
            // reference badges Home, Blocked and Review alike on its single
            // attention colour (SmartViewSidebar.badgeView takes
            // PuffinTheme.Chrome.attention, no per-filter branch), deepened
            // until white digits clear contrast on it. The per-view status
            // colours stay where the reference also varies them -- the row
            // glyphs and the transcript -- but a count is a count.
            const theme::Color countColor = theme::attention_badge();
            // A FILLED pill, not bare digits: the reference draws a shelf
            // row's attention count on the attention colour with white
            // digits (SmartViewSidebar.badgeView -> filledPill, a capsule,
            // 1pt vertical and 5pt horizontal padding, monospaced). The
            // count is the thing on this row that asks for something, and a
            // faint number beside a faint label does not ask.
            div(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(countText)
                    .with_size(ComponentSize{pixels(svBadgeW), pixels(kBadgeD)})
                    .with_margin(Margin{.top = pixels(0.0f),
                                        .right = pixels(0.0f),
                                        .bottom = pixels(kBadgeLift),
                                        .left = pixels(0.0f)})
                    .with_custom_background(countColor)
                    .with_custom_text_color(theme::on_fill(countColor))
                    .with_font_size(badge_font_px())
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(1.0f)
                    .with_debug_name("sv_count"));
        }
    }

    // What a named folder IS (its own section, excluded from the Recent
    // catch-all) is `ecs::model::is_named_folder`, next to the collection that
    // sorts sessions into one or the other.
    // A section's header: a Space by its name (the Space list answers; one
    // it has not heard of reads "Space"), a folder by its path. Not its
    // emoji: no loaded face has colour glyphs and a missing one draws
    // nothing, leaving a blank where the emoji was (afterhours_gaps.md #48).
    static std::string section_display_name(const AppComponent& app, const std::string& key) {
        if (model::is_web_folder_section(key)) {
            if (const auto* f = app.webFolders.find(key.substr(7))) return f->name;
            return "Folder";
        }
        // Group by Origin: the heading IS the origin term, the same word the
        // web's origin: search takes.
        if (model::is_origin_section(key)) return key.substr(7);
        if (model::is_node_section(key)) {
            const std::string node = key.substr(5);
            return node.empty() ? std::string("No node") : node;
        }
        if (!model::is_space_section(key)) return folder_display_name(key);
        const std::string id = key.substr(6);
        for (const auto& sp : app.spaces)
            if (sp.id == id) return sp.name.empty() ? std::string("Space") : sp.name;
        return "Space";
    }

    static std::string folder_display_name(const std::string& folder) {
        size_t end = folder.size();
        while (end > 0 && (folder[end - 1] == '/' || folder[end - 1] == '\\'))
            --end;
        if (end == 0) return folder;
        const size_t slash = folder.find_last_of("/\\", end - 1);
        return folder.substr(slash == std::string::npos ? 0 : slash + 1,
                             end - (slash == std::string::npos ? 0 : slash + 1));
    }

    int folder_base(const std::string& key) {
        const auto [it, inserted] = folderBases_.emplace(key, nextFolderBase_);
        if (inserted) nextFolderBase_ += 1000;
        return it->second;
    }

    // Which rendered GROUP a session belongs to — the key its manual row order
    // is filed under. A named folder is its own group; everything else lands in
    // the headerless catch-all, which renders under the "recent" key.
    static std::string group_key_for(const api::SessionSummary& s) {
        const std::string& section = model::section_of(
            s, model::grouping_from(Settings::get().get_session_grouping()));
        return model::is_named_folder(section) ? section : std::string("recent");
    }

    static const std::string& more_key(const std::string& key,
                                       std::string& scratch) {
        return ecs::more_key(key, scratch);
    }

    // How many of a group's `total` members will actually be rendered.
    //
    // Computed ONCE per group, in render_folder, and handed to render_group --
    // the two disagreeing would be a sidebar that sorts one prefix and renders
    // another, and the surest way for them to agree is for there to be one
    // answer rather than two derivations of it.
    int visible_limit(const AppComponent& app, const std::string& key,
                      int total, int cap) {
        // A live search used to show ALL matches uncapped, on the reasoning
        // that the filter has already narrowed the list and hiding matches
        // behind "show more" would defeat it. That reasoning holds for a query
        // that narrows to a handful and fails completely for the FIRST
        // KEYSTROKE, which narrows nothing: at a 2020-session catalog, typing
        // "r" rendered every match -- 10,615 entities and 18 ms a frame,
        // thirteen times the idle cost of the same list, and it got worse with
        // every session in the catalog.
        //
        // A search result list is a list. It gets the same cap and the same
        // "Show N more" affordance as the unfiltered one, which is what that
        // affordance is for. The count in the header is still the true number
        // of matches, so the search still ANSWERS with all of them; it just
        // does not draw all of them.
        //
        // The query is no longer an input here at all. It still force-expands
        // a COLLAPSED group (render_group_header) and that rule is still
        // right: a match must not be hidden behind a fold. A cap does not hide
        // a match, it defers it to a click.
        const bool expandedMore =
            app.collapsedFolders.count(more_key(key, moreKeyScratch_)) > 0;
        return (expandedMore || total <= cap) ? total : cap;
    }

    // ---- row virtualization ---------------------------------------------
    //
    // Which slice of a group's rows is worth BUILDING this frame.
    //
    // `visible_limit` above answers a product question -- how much of this
    // list has the user asked to see. This answers the cost question: of the
    // rows they asked for, which ones are on screen. They are different
    // numbers and the gap between them is unbounded. A person with two
    // thousand threads who clicks "Show 1962 more..." has asked for two
    // thousand rows and can see about thirteen; before this, the sidebar built
    // all two thousand, every frame, forever -- 6645 entities and 17.2 ms of
    // CPU a frame against 461 and 1.55 for the same list capped.
    //
    // Rows are a fixed kRowHeight tall, so the slice is arithmetic rather than
    // a hit test: the first row is the offset divided by the pitch. Two
    // spacers stand in for the rows that were not built, so the content height
    // -- and therefore the scrollbar, the clamp, and where a given row lands
    // -- is exactly what it would be if every row were there.
    struct RowWindow {
        int first = 0;
        int last = 0;
        float above = 0.0f;
        float below = 0.0f;
        [[nodiscard]] bool whole(int limit) const {
            return first == 0 && last == limit;
        }
    };

    // Rows kept alive on each side of the viewport.
    //
    // The build runs before autolayout and before ease_scroll, so the offset
    // read here is a frame stale by exactly the distance the easing is about
    // to travel -- which is `pending` below, and is therefore covered exactly
    // rather than guessed at. That is what lets the constant be small: it is
    // not a fling budget, it is slack against rounding and against a row that
    // is a fraction of a pitch taller than kRowHeight.
    static constexpr int kOverscanRows = 3;
    // The row ids run base+1 .. base+window, and the two spacers and the
    // "Show N more..." row sit at base+197, base+198 and base+199. A window
    // this size cannot reach them. It is also 12x the tallest sidebar anyone
    // has: 190 rows at kRowHeight is a 6080 px column.
    static constexpr int kMaxWindowRows = 190;
    static constexpr int kFlingOverscanRows = 32;

    RowWindow row_window(Entity& parent, int limit, bool uniformHeight) const {
        RowWindow w;
        w.last = limit;
        // A search result carries a snippet under its row, so the rows are no
        // longer one height and the arithmetic above does not hold. Searching
        // is already capped at a viewport by visible_limit, so there is
        // nothing here to win.
        if (!uniformHeight) return w;
        if (!parent.has<afterhours::ui::HasScrollView>()) return w;
        const auto& sv = parent.get<afterhours::ui::HasScrollView>();
        const float viewH = sv.viewport_or_zero().y;
        // Frame one: nothing has been measured yet. Build the lot; the cap
        // still bounds it, and by frame two there is a viewport to read.
        if (viewH <= 0.0f) return w;

        // Where the view is ABOUT to be, not only where it is. The offset
        // eases toward the target after this runs, so the rows between the two
        // are the ones that would otherwise be missing for a frame. Bounded at
        // kFlingOverscanRows: a fling of more than a thousand pixels in one
        // frame is a fling, and one frame of partial fill inside it is not
        // something a person can see -- whereas a window sized to an unbounded
        // fling is a fling that costs what the whole list used to.
        const float pending =
            std::fabs(sv.scroll_target.y - sv.scroll_offset.y);
        const int overscan =
            kOverscanRows +
            std::min(kFlingOverscanRows,
                     static_cast<int>(pending / kRowHeight) + 1);

        int first = static_cast<int>(sv.scroll_offset.y / kRowHeight) - overscan;
        if (first < 0) first = 0;
        int span = static_cast<int>(viewH / kRowHeight) + 2 + 2 * overscan;
        if (span > kMaxWindowRows) span = kMaxWindowRows;
        int last = first + span;
        if (last > limit) {
            // At the end of the list the window would otherwise shrink, so the
            // last screenful of a long list would build fewer rows than every
            // other screenful of it. Give the span back at the top instead:
            // the window is then the same size wherever it sits, which is what
            // makes "how much does a scrolled frame cost" one number and not a
            // function of where you stopped.
            last = limit;
            first = last - span;
            if (first < 0) first = 0;
        }
        w.first = first;
        w.last = last;
        w.above = static_cast<float>(first) * kRowHeight;
        w.below = static_cast<float>(limit - last) * kRowHeight;
        return w;
    }

    // The stand-in for rows that were not built. One entity, the exact height
    // of the rows it replaces, so every measurement downstream of it -- the
    // scroll view's content size, the scrollbar thumb, the y a row lands at --
    // is the number it would have been.
    void render_row_spacer(UIContext<InputAction>& ctx, Entity& parent, int id,
                           float h) {
        if (h <= 0.0f) return;
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("sb_row_spacer"));
    }

    // ---- folder group ----
    // Renders a collapsible folder from the members `SidebarBuckets` filed
    // under this key in its single pass over the catalog. Returns the number
    // of chat rows actually rendered (used by the caller to drive the search
    // no-results state). `q` is the already-lowercased search query.
    //
    // `archivedStyle` is a COLOUR, not a filter. It used to select the members
    // too (`match = is_archived(s)`), and renaming it is how a future caller
    // finds that out before passing true and getting whatever bucket it was
    // handed.
    int render_folder(UIContext<InputAction>& ctx, Entity& parent, int base,
                      const std::string& name, const std::string& key,
                      const std::vector<const api::SessionSummary*>& collected,
                      AppComponent& app, const std::string& q, float panelW,
                      bool archivedStyle = false, bool catchAll = false,
                      bool headerless = false, int cap = kBucketCap) {
        // A copy, because the sort and the manual row order below mutate it
        // and the bucket is kept across frames. Reused so the copy costs no
        // allocation once the catalog has been seen at its largest.
        std::vector<const api::SessionSummary*>& members = members_;
        members.assign(collected.begin(), collected.end());
        const model::FolderState folderState = model::folder_state(
            members, buckets_.hidden(key),
            model::catalog_read(app.liveListSeen, app.listError));
        // A folder with no (matching) members. With an active query this is
        // what drops non-matching folders out of the tree; without one a
        // named folder keeps its header and the header says why it is bare.
        if (members.empty()) {
            rowsRendered_ = 0;  // the row audit, below; nothing was drawn
            rowsMatched_ = 0;
            rowsFirst_ = 0;
            if (q.empty() && !catchAll && !headerless)
                render_group_header(ctx, parent, base, name, key, folderState,
                                    archivedStyle ? theme::text_faint()
                                                  : theme::text_secondary(),
                                    app, q, panelW);
            return 0;
        }
        const int total = static_cast<int>(members.size());
        const int limit = visible_limit(app, key, total, cap);

        // Per Gabe: do NOT day-bucket. Both named folders and the Recent
        // catch-all render as a single FLAT list, newest-first. (The old
        // Today/Yesterday/Prev-week time grouping + render_time_groups were
        // removed — dead per this decision, ponytail types pass 2026-08-03.)
        if (catchAll) {
            // Newest first, ties broken by id.
            //
            // The tie-break is not cosmetic. `updated_at` is a whole number of
            // seconds and a real catalog has plenty of rows sharing one, so
            // without it the order among tied rows is whatever the sort
            // algorithm happens to leave -- which means the list can reshuffle
            // for no reason the user can see, and it means the partial sort
            // below could legitimately render a DIFFERENT set of rows than the
            // full sort did. With it the order is a total order: one answer,
            // independent of how it was reached.
            // model::sidebar_before: starred first, then newest, then id.
            // The tie-break and the reason the pin lives in the COMPARATOR
            // rather than in a partition after the sort are both written up
            // where it is defined -- the short version is that partial_sort
            // leaves the tail arbitrary, so a partition could only order the
            // starred rows it found there by nothing.
            // Settings > General > Sort threads by: Oldest first swaps the
            // comparator and nothing else -- the pin still lifts, the prefix
            // argument below holds for any total order.
            const auto newestFirst =
                model::sidebar_order_for(Settings::get().get_sort_order());
            // Sort only as far as the rows that will be drawn. The list is
            // capped at roughly two viewports, so at a 2000-session catalog a
            // full sort ordered 2000 rows to show forty of them, every frame.
            //
            // Sorting a prefix is safe against the pinned-row pass that
            // follows, and the argument is worth writing down because it is
            // the only thing making this legal: apply_row_order moves the
            // pinned rows to the front while preserving the relative order of
            // the rest, and at most `limit` rows are then rendered. If P of
            // them are pinned, the other limit-P come from the non-pinned
            // sequence -- whose first limit-P entries all lie inside the
            // sorted prefix, because the prefix holds `limit` rows and lost at
            // most P of them to the partition.
            //
            // The star is INSIDE this sort rather than after it, so the
            // argument above is untouched: partial_sort still leaves a
            // correctly-ordered prefix of `limit`, and the rows the star lifts
            // are lifted by the comparator, not out of the unsorted tail.
            hanabi::prof::Scope _psort("sidebar.sort");
            if (limit < total)
                std::partial_sort(members.begin(), members.begin() + limit,
                                  members.end(), newestFirst);
            else
                std::sort(members.begin(), members.end(), newestFirst);
            // Hysteresis holds a row against ACTIVITY overtaking it; a creation
            // order has no overtaking, so it has nothing to hold.
            if (!Settings::get().sort_uses_created_at()) {
                std::vector<const api::SessionSummary*> head(
                    members.begin(), members.begin() + std::min(limit, total));
                hanabi::sidebar_hysteresis::apply(
                    head, hysteresis_[key], capture_clock::inbox_now(),
                    [](const api::SessionSummary* s) { return s->id; },
                    [](const api::SessionSummary* s) { return s->updated_at; });
                std::copy(head.begin(), head.end(), members.begin());
            }
        } else if (Settings::get().sort_uses_created_at()) {
            // A named folder keeps the catalog's activity order by default;
            // the reference's Sort by applies to every section, so Oldest
            // first orders it too.
            std::sort(members.begin(), members.end(),
                      model::sidebar_order_for(Settings::get().get_sort_order()));
        }
        // The rows the user has hand-arranged rise to the top of the group in
        // the order they were left in; everything else keeps the activity order
        // just established. A folder with no manual order is untouched here.
        {
            auto it = app.rowOrder.find(key);
            if (it != app.rowOrder.end())
                model::apply_row_order(members, it->second);
        }
        // The list AS DRAWN: parents [0, limit) with their unfolded children
        // beneath them. The virtual window, the spacers, the scroll extent
        // and the drop mapping all read this sequence, so a child is a row to
        // every one of them at once. Rebuilt only when something it depends
        // on moved -- the folder's members, the sub-agent catalog, or which
        // parents are open -- never per frame.
        const VisibleKey vk{key, buckets_.rebuilds(), app.subagentCatalogRevision,
                            app.expandedRevision, app.rowOrderRevision, limit,
                            static_cast<int>(members.size()), q,
                            hysteresis_[key].reorders,
                            Settings::get().get_sort_order(),
                            app.createdAtRevision};
        // One cache per folder: PINNED and RECENTS both draw every frame,
        // and a single slot would rebuild on every alternation.
        VisibleCache& vc = visibleByFolder_[key];
        if (!(vk == vc.key)) {
            model::flatten_visible(members, limit, childIndex_,
                                   app.expandedParents, vc.rows);
            vc.key = vk;
        }
        visible_ = &vc.rows;
        return render_group(ctx, parent, base, name, key, members, app, q,
                            panelW, archivedStyle, headerless, cap, limit,
                            row_window(parent, static_cast<int>(vc.rows.size()),
                                       q.empty()),
                            folderState);
    }

    struct VisibleKey {
        std::string folder;
        std::size_t bucketsRev = 0;
        std::uint64_t subagentRev = 0;
        std::uint64_t expandedRev = 0;
        std::uint64_t orderRev = 0;
        int limit = -1;
        int members = -1;
        std::string query;
        std::uint64_t hysteresisRev = 0;
        // The order the members were sorted in, and the creation times that
        // order reads: either moving re-sorts the drawn list.
        std::string sortOrder;
        std::uint64_t createdAtRev = 0;
        bool operator==(const VisibleKey& o) const {
            return folder == o.folder && bucketsRev == o.bucketsRev &&
                   subagentRev == o.subagentRev && expandedRev == o.expandedRev &&
                   orderRev == o.orderRev && limit == o.limit &&
                   members == o.members && query == o.query &&
                   hysteresisRev == o.hysteresisRev &&
                   sortOrder == o.sortOrder && createdAtRev == o.createdAtRev;
        }
    };
    struct VisibleCache {
        VisibleKey key;
        std::vector<model::VisibleRow> rows;
    };
    std::unordered_map<std::string, VisibleCache> visibleByFolder_;
    // The folder being drawn right now; set by render_folder for render_group.
    const std::vector<model::VisibleRow>* visible_ = nullptr;

    // ---- collapsible group header (shared by folders + time-groups) ----
    // Renders the chevron + name + right-aligned count header for a group and
    // wires its click-to-collapse. Returns the resolved `collapsed` state so
    // the caller knows whether to emit body rows. `count` is shown in the
    // unified count column so folder heads + time-group heads land flush with
    // the smart-view counts.
    static theme::Color folder_count_color(const model::FolderState& f) {
        switch (f.read) {
            case model::CatalogRead::Failed: return theme::destructive();
            case model::CatalogRead::Loading: return theme::text_faint();
            case model::CatalogRead::Fresh: break;
        }
        return f.attention > 0 ? theme::accent() : theme::text_faint();
    }

    bool render_group_header(UIContext<InputAction>& ctx, Entity& parent,
                             int base, const std::string& name,
                             const std::string& key,
                             const model::FolderState& folderState,
                             theme::Color headColor, AppComponent& app,
                             const std::string& q, float panelW) {
        bool collapsed = app.collapsedFolders.count(key) > 0;
        // A live search overrides collapse: matches must be visible, so a
        // matching group auto-expands while filtering (mirrors the mock).
        if (!q.empty()) collapsed = false;

        // Header row. Right pad is kCountRightPad so the count's right edge
        // lines up with the smart-view / other-group counts (unified column).
        auto head = div(ctx, mk(parent, base),
            ComponentConfig{}
                // A section header is a CLICK TARGET (it folds the section),
                // so it owes the same minimum as every other control. It
                // was 26 and never noticed, because the catch-all had no
                // header until the sections landed.
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::control::kComfortableHitTarget)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(4),
                                      .right = pixels(kCountRightPad),
                                      .bottom = pixels(4), .left = pixels(10)})
                .with_custom_background(theme::chrome::sidebar())
                .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.3f)
                .with_debug_name("folder_head_" + name));

        // Clicking the header toggles collapse for this key. Disabled while a
        // query is active (results stay pinned open).
        head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        // A Space's header offers Space settings… on right-click.
        if (model::is_space_section(key) && right_pressed_in(ctx, app, head.ent()))
            app.open_view_menu(std::string(kSpaceMenuPrefix) + key.substr(6), ctx.mouse.pos.x,
                               ctx.mouse.pos.y);
        // A web-app folder's header offers Rename / Delete on right-click.
        if (model::is_web_folder_section(key) && right_pressed_in(ctx, app, head.ent()))
            app.open_view_menu(std::string(kFolderMenuPrefix) + key.substr(7), ctx.mouse.pos.x,
                               ctx.mouse.pos.y);
        if (q.empty() &&
            head.ent().get<afterhours::ui::HasClickListener>().down) {
            if (app.collapsedFolders.count(key)) {
                app.collapsedFolders.erase(key);
                // Re-expanding a bucket returns it to the CAPPED view: clear
                // any prior "show all" opt-in so re-opening never dumps the
                // full wall (defect #2 — progressive disclosure resets on
                // collapse). The user must click "Show N more…" again to see
                // the long list. This guarantees no bucket renders its full
                // body (e.g. 84 rows) just from a header expand — only an
                // explicit "Show more" does.
                app.collapsedFolders.erase(more_key(key, moreKeyScratch_));
            } else {
                app.collapsedFolders.insert(key);
            }
            // Any explicit per-group toggle drops out of "fold all" mode.
            app.foldAllFolders = false;
        }

        // Chevron: down = expanded, right = collapsed (drawn triangle; the
        // atlas has no chevron-right).
        div(ctx, mk(head.ent(), 1),
            ComponentConfig{}
                .with_label(" ")
                .with_size(ComponentSize{pixels(16), pixels(18)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([collapsed, headColor](RectangleType rect) {
                    draw_chevron(rect, collapsed, headColor);
                })
                .with_debug_name("folder_chevron"));
        // Name column: explicit pixel width so the count column starts at the
        // same x for every group. leftInset = head left pad (10); leadSlot =
        // the 16px chevron. At narrow widths the trailing count is dropped
        // (not clamped into an overflow) so the NoWrap header never overflows
        // + churns solve_violations — see the row width note.
        //
        // Count slot sized to its own text plus kAhTextInset and left-aligned,
        // for the reason spelled out over the smart-view count: right-aligned
        // text can never be flush (afterhours_gaps.md #84).
        const float kHeadContent = panelW - 10.0f - kCountRightPad;
        std::string headCountText =
            model::folder_count_label(folderState);
        // "(7)", the reference's own spelling of a section's count
        // (SidebarSection.headerDetail: `count.map { "(\($0))" }`). The
        // wordier readings -- "empty", "3 hidden", "2 need you / 9" -- stay
        // for the states the reference has no equivalent of, because a
        // number in parentheses cannot say them.
        if (!headCountText.empty() &&
            headCountText.find_first_not_of("0123456789") == std::string::npos)
            headCountText = "(" + headCountText + ")";
        const float headCountW =
            std::ceil(theme::text_px(headCountText.c_str(), theme::type::SM)) +
            kAhTextInset;
        bool headShowCount = (kHeadContent - 16.0f - 30.0f) >= headCountW;
        float headNameW = headShowCount
                              ? (kHeadContent - 16.0f - headCountW)
                              : (kHeadContent - 16.0f);
        if (headNameW < 16.0f) headNameW = 16.0f;
        div(ctx, mk(head.ent(), 4),
            ComponentConfig{}
                .with_label(fmtutil::to_upper(std::string(name)))
                .with_size(ComponentSize{pixels(headNameW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(headColor)
                .with_font_size(theme::type::MD)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("folder_name"));
        if (headShowCount)
        div(ctx, mk(head.ent(), 2),
            ComponentConfig{}
                .with_label(headCountText)
                .with_size(ComponentSize{pixels(headCountW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(folder_count_color(folderState))
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("folder_count"));

        return collapsed;
    }

    // ---- render one collapsible group (header + its rows) ----
    // `members` is the pre-collected, already-filtered row list for this group.
    // Returns the group's member count (so the caller drives the no-results
    // state); a collapsed group still counts (its header stays visible).
    int render_group(UIContext<InputAction>& ctx, Entity& parent, int base,
                     const std::string& name, const std::string& key,
                     const std::vector<const api::SessionSummary*>& members,
                     AppComponent& app, const std::string& q, float panelW,
                     bool archived, bool headerless, int cap, int limit,
                     const RowWindow& win, const model::FolderState& folderState) {
        if (members.empty()) return 0;
        // Headerless: unfoldered sessions render as a plain flat list with NO
        // folder header (per Gabe: "only keep the real folders" — no invented
        // "Recent" folder). Still capped with a "show more" so it can't dump a
        // 200-row wall.
        if (!headerless) {
            theme::Color headColor =
                archived ? theme::text_faint() : theme::text_secondary();
            bool collapsed = render_group_header(
                ctx, parent, base, name, key, folderState, headColor, app, q,
                panelW);
            // Collapsed: header only, no body rows.
            if (collapsed) return static_cast<int>(members.size());
        }

        // Defect #2: a single heavy bucket (e.g. real data landing ~92
        // sessions in "Yesterday") is still a scroll-pit even though it has a
        // header — the finer time-bucketing MOVED the pile, it didn't SPLIT
        // it. So within an expanded group we CAP the visible rows at `cap`
        // and, when there are more, render a "Show N more…" expander
        // row instead of the full wall. Clicking it flips a per-group "show
        // all" flag so the user opts into the long list explicitly. This is
        // the standard chat-app fix and it GUARANTEES no single section
        // renders a 90-row wall on first open, regardless of how the backend
        // clusters timestamps.
        //
        // `cap` defaults to kBucketCap (named folders / time buckets), but the
        // headerless catch-all passes a larger, viewport-sized cap so it FILLS
        // the scroll area with the "Show N more…" button riding at the bottom
        // (V6) instead of leaving empty space below a fixed ~12-row cap.
        //
        // The expanded state is stored in the existing collapsedFolders set
        // (no new AppComponent field — that component is owned elsewhere) under
        // a distinct "__more_<key>__" sentinel so it never collides with a
        // real folder/bucket key or the collapse keys. Presence = expanded.
        // A live search (q non-empty) shows ALL matches uncapped — the filter
        // has already narrowed the list and hiding matches behind "show more"
        // would defeat the search.
        const int total = static_cast<int>(members.size());
        const bool expandedMore = limit >= total;
        // For the row audit (HANABI_ROW_AUDIT=1); see the label below. This is
        // rows BUILT, which since virtualization is the window and not the
        // cap: the cap is a claim about what the user asked for and the window
        // is the claim about what the frame costs, and only the second one is
        // what the audit exists to assert.
        rowsRendered_ = win.last - win.first;
        rowsMatched_ = total;
        rowsFirst_ = win.first;

        int i = 0;
        // ---- drag-to-reorder over the RENDERED band ----------------------
        // The rows below are contiguous and all kRowHeight tall, so one y (the
        // first row's) plus the count is the whole geometry the gesture needs:
        // the drop slot is a subtraction, not a hit test per row. That is what
        // keeps a drag the same cost in a folder holding thousands of rows as
        // in one holding ten — nothing off-screen is consulted, because nothing
        // off-screen is rendered.
        auto& drag = app.rowDrag;
        const bool dragIsHere = drag.live && drag.folderKey == key;
        float bandY = 0.0f;
        bool haveBand = false;
        std::vector<std::string> renderedIds;
        renderedIds.reserve(static_cast<size_t>(win.last - win.first));

        render_row_spacer(ctx, parent, base + kSpacerAboveIdOffset, win.above);

        int lastVisual = win.first;
        for (int idx = win.first; idx < win.last; ++idx) {
            const model::VisibleRow& vr = (*visible_)[static_cast<size_t>(idx)];
            const auto* s = vr.s;
            lastVisual = idx + 1;
            // The DRAG slot is the row's place in the list; the widget ID is
            // its place in the WINDOW. They have to be different numbers. A
            // reorder records where a row sits among its peers, so it needs
            // the absolute index -- but an id derived from that index would
            // mint a fresh entity for every row scrolled past and never retire
            // one (the retirement gap upstream closed in 2393fe3), which is
            // the leak this change exists to avoid, dressed
            // up as a fix. Keying on the window slot means the same handful of
            // entities are re-used as the list moves under them, which is what
            // an immediate-mode row is.
            const int slot = idx;
            const int rowId = base + 1 + (++i);
            if (vr.child) {
                // A child is a full row, indented so its glyph sits under
                // the parent's title; never a folder member, never a drop
                // target, never a drag source.
                auto wrap = div(ctx, mk(parent, rowId),
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f), pixels(kRowHeight)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_padding(Padding{.left = pixels(kChildIndent)})
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_debug_name("child_row_wrap"));
                const afterhours::EntityID childEnt = render_chat_row(
                    ctx, wrap.ent(), 1, *s, app, archived, panelW - kChildIndent);
                if (!haveBand) {
                    auto opt = EntityHelper::getEntityForID(childEnt);
                    if (opt.valid() && opt->has<afterhours::ui::UIComponent>()) {
                        bandY = opt->get<afterhours::ui::UIComponent>().rect().y;
                        haveBand = true;
                    }
                }
                (void)slot;
                continue;
            }
            // While searching, a row carries the line it matched on, with the
            // matched words lit. Without it the list says WHICH threads
            // matched and never WHY, which for a content match is the whole
            // answer. The row and its snippet go inside one wrapper so the
            // snippet needs no id range of its own (the row ids are already
            // dense, and a second series would collide with a long result
            // list).
            snippet_for(*s, app, q, snippetScratch_);
            afterhours::EntityID rowEnt;
            if (snippetScratch_.empty()) {
                rowEnt = render_chat_row(ctx, parent, rowId, *s, app, archived,
                                         panelW);
            } else {
                auto wrap = div(ctx, mk(parent, rowId),
                    ComponentConfig{}
                        .with_size(ComponentSize{percent(1.0f),
                                                 pixels(kRowHeight + kSnippetH)})
                        .with_flex_direction(FlexDirection::Column)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_debug_name("sb_result"));
                rowEnt = render_chat_row(ctx, wrap.ent(), 1, *s, app, archived,
                                         panelW);
                render_snippet(ctx, wrap.ent(), snippetScratch_, q, panelW);
            }
            renderedIds.push_back(s->id);
            if (!haveBand) {
                auto opt = EntityHelper::getEntityForID(rowEnt);
                if (opt.valid() &&
                    opt->has<afterhours::ui::UIComponent>()) {
                    bandY = opt->get<afterhours::ui::UIComponent>().rect().y;
                    haveBand = true;
                }
            }
            // A row is being HELD when it owns `active` with the button down —
            // afterhours keeps active on the pressed element once the cursor
            // leaves it, which is exactly what a drag needs. Rows past the
            // pinned-prefix cap are not draggable: their new place could not be
            // recorded, and a gesture that silently does nothing is worse than
            // one that never starts.
            if (ctx.mouse.left_down && ctx.is_active(rowEnt) &&
                static_cast<size_t>(slot) < model::kRowOrderMax) {
                if (drag.sessionId != s->id) {
                    drag = AppComponent::RowDrag{};
                    drag.sessionId = s->id;
                    drag.folderKey = key;
                    // PARENT space, not the visible sequence: a reorder
                    // moves the row among its peers, and the children
                    // above it on screen are not peers.
                    drag.fromIndex = static_cast<size_t>(vr.parentIndex);
                    (void)slot;
                }
                // afterhours has already decided this press moved far enough to
                // stop being a click (MousePointerState::press_moved), and it
                // withholds the row's click on the same test — so a drag never
                // also opens the thread and nothing here has to suppress it.
                if (ctx.mouse.press_moved) drag.live = true;
            }
        }

        render_row_spacer(ctx, parent, base + kSpacerBelowIdOffset, win.below);

        if (drag.folderKey == key && !drag.sessionId.empty() && haveBand &&
            !renderedIds.empty()) {
            // The gap under the pointer is a VISUAL gap (children are rows
            // on screen); the folder is reordered by PARENTS only, so the
            // visual gap maps to a parent index -- a gap inside a parent's
            // open children lands after that parent -- and the line is
            // drawn at the visual gap.
            drag.visibleIds = renderedIds;
            const int visualGap = static_cast<int>(model::compute_row_drop_index(
                ctx.mouse.pos.y, bandY, kRowHeight,
                static_cast<std::size_t>(lastVisual - win.first)));
            const std::vector<model::VisibleRow> window(
                visible_->begin() + win.first, visible_->begin() + lastVisual);
            drag.dropIndex = static_cast<decltype(drag.dropIndex)>(
                model::parent_drop_index(window, visualGap));
            // The line sits on the leading edge of the slot being dropped into,
            // which is where the row will actually come to rest.
            drag.lineY = bandY + kRowHeight * static_cast<float>(visualGap);
        }

        // Drop. The manual order is sidebar-owned state (not the shared
        // sessions vector), so it is applied right here rather than parked as a
        // request: the geometry that decided the slot is only in hand now.
        if (ctx.mouse.just_released && dragIsHere && !drag.visibleIds.empty()) {
            auto next = model::reorder_rows(drag.visibleIds, drag.sessionId,
                                            drag.dropIndex);
            app.rowOrder[key] = next;
            ++app.rowOrderRevision;
            if (key == "pinned") app.note_pin_arrangement(next);
            Settings::get().set_row_order(key, std::move(next));
            drag = AppComponent::RowDrag{};
        }

        // "Show N more…" expander (only when capped). Clicking adds the more-
        // key so the next frame renders every row. Placed at the TOP of the
        // slot's id range (base + kMoreRowIdOffset) so it never collides with a
        // body row id (base + 1 .. base + total).
        if (!expandedMore && total > cap) {
            const int hidden = total - cap;
            auto more = div(ctx, mk(parent, base + kMoreRowIdOffset),
                ComponentConfig{}
                    .with_label("Show " + std::to_string(hidden) + " more\xe2\x80\xa6")
                    .with_size(ComponentSize{
                        percent(1.0f),
                        pixels(hanabi::control::kComfortableHitTarget)})
                    // V7: align the "Show N more…" label with the thread-row
                    // TITLE text above it, not the row's left edge. A thread
                    // row's title begins after the row left inset (22px) PLUS
                    // its leading status-glyph slot (kGlyphW = 12px), so its
                    // text starts at 34px. The old 22px here left the label
                    // flush under the glyph column instead of under the titles;
                    // matching 22 + kGlyphW lands "Show N more…" directly under
                    // the thread titles so it reads as part of the same list.
                    .with_padding(Padding{.top = pixels(2), .right = pixels(8),
                                          .bottom = pixels(2),
                                          .left = pixels(kRowLeftInset + kGlyphW +
                                                         kRowTitlePad)})
                    .with_custom_background(theme::chrome::sidebar())
                    .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                    .with_custom_text_color(theme::text_faint())
                    .with_font_size(theme::type::ROW)
                    .with_alignment(TextAlignment::Left)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_roundness(0.3f)
                    .with_debug_name("sb_show_more"));
            more.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            if (more.ent().get<afterhours::ui::HasClickListener>().down) {
                app.collapsedFolders.insert(more_key(key, moreKeyScratch_));
            }
        }
        return total;
    }



    // ---- search snippets -------------------------------------------------
    // The line a matching row matched ON. Preference order is "the sentence
    // the user would recognise": a transcript we are already holding in memory
    // beats the list's one-line preview. The DISK cache is not read here even
    // though the filter matches against it — that is a file read per row per
    // frame, and this runs inside the render loop; a row that matched on
    // cached content it cannot afford to re-read falls back to its preview
    // (see the REPORT).
    void snippet_for(const api::SessionSummary& s, AppComponent& app,
                     const std::string& q, std::string& out) {
        out.clear();
        if (q.empty()) return;
        queryLower_.assign(q);
        for (char& c : queryLower_) c = fmtutil::lower_ch(c);
        if (const api::Session* held = app.transcriptCache.peek(s.id)) {
            for (const auto& m : held->messages) {
                if (m.role != api::Role::User &&
                    m.role != api::Role::Assistant)
                    continue;
                if (hanabi::snippet_highlight::extract_into(out, m.text,
                                                            queryLower_))
                    return;
            }
        }
        if (hanabi::snippet_highlight::extract_into(out, s.preview,
                                                    queryLower_))
            return;
        // A title match has nothing lit in it; the preview is still the most
        // useful line to put under the title, so it renders plain.
        out.assign(s.preview);
    }

    // The snippet line itself. NO padding: the highlight bands are placed from
    // the element's own rect plus the renderer's text margin (gap #51), so a
    // padded element would put the text somewhere the bands are not. The
    // indent is a margin, which moves the element and its text together.
    void render_snippet(UIContext<InputAction>& ctx, Entity& parent,
                        const std::string& text, const std::string& q,
                        float panelW) {
        const float indent = kRowLeftInset + kGlyphW + kRowTitlePad;
        float w = panelW - indent - 12.0f;
        if (w < 40.0f) w = 40.0f;
        const auto ep = mk(parent, 2);
        auto& sd = ep.first.get().addComponentIfMissing<ecs::LineDrawState>();
        sd.text = text;
        sd.query = q;
        ecs::LineDrawState* sdp = &sd;
        div(ctx, ep,
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(w), pixels(kSnippetH)})
                .with_margin(Margin{.left = pixels(indent)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_on_draw_bg([sdp](RectangleType r) {
                    hanabi::snippet_highlight::draw(r, sdp->text, sdp->query,
                                                    theme::type::SM);
                })
                .with_debug_name("sb_snippet"));
    }

    // ---- high-signal chat row ----
    // `panelW` is the live sidebar width (LayoutComponent::sidebar.width).
    // Returns the row entity's id so the caller can read its laid-out rect and
    // its press state for drag-to-reorder.
    afterhours::EntityID render_chat_row(UIContext<InputAction>& ctx,
                                         Entity& parent, int id,
                                         const api::SessionSummary& s,
                                         AppComponent& app, bool archived,
                                         float panelW) {
        hanabi::prof::tick("sidebar.rows_built");
        const SidebarGlyph mark = sidebar_glyph(s);

        // ---- STABLE row hover (fixes the "star hover flashes the whole row")
        // The trailing star is a real clickable child of the row, and hot is a
        // single entity: the moment the pointer crosses from the row body onto
        // the star, hot flips to the star, is_hot(row) goes false, and the row
        // drops its hover wash for exactly those frames — the whole row flashes.
        // The wash is therefore baked into the row's BASE fill, asking about the
        // whole subtree rather than the row entity alone, so the fill is
        // identical no matter which of {row, star} currently owns hot.
        // An unhovered row stays plain.

        // Row height is the MEASURED Puffin pitch (kRowHeight = 32). Full
        // bleed, square corners: the hover wash runs edge to edge.
        auto row = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), pixels(kRowHeight)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(6),
                                      .right = pixels(kCountRightPad),
                                      .bottom = pixels(6),
                                      .left = pixels(kRowLeftInset)})
                .with_custom_background(theme::chrome::sidebar())
                .with_custom_hover_bg(theme::hover_over(theme::chrome::sidebar()))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                // Open on RELEASE, not press. afterhours withholds a click
                // whose press moved past the drag threshold, but only on the
                // release test — a press-activated row would have opened the
                // thread before the drag it was starting could be seen.
                .with_click_activation(ClickActivationMode::Release)
                .with_roundness(0.0f)
                .with_debug_name("chat_row"));
        // The row's SESSION identity for a script, as a 2px marker at
        // the row's centre: `click_ui chat_row_id_t2` lands on the row it
        // means whatever the title is drawn as (the title ellipsises by
        // measured width, and a display string is not an identity). A marker
        // rather than a per-session row name, so every exact reader of
        // `chat_row` -- expect_no_ui, hover_ui, the soak ledger's per-name
        // widget counts -- keeps one name for one kind of row. It carries a
        // real (transparent, pointer-blind) size because e2e lookups now
        // click the visible centre of a clipped rect, and a zero-size rect
        // has none.
        div(ctx, mk(row.ent(), 97),
            ComponentConfig{}
                .with_absolute_position()
                .with_translate(panelW * 0.5f, kRowHeight * 0.5f)
                .with_size(ComponentSize{pixels(2), pixels(2)})
                .with_ignore_pointer_events()
                .with_transparent_bg()
                .with_debug_name("chat_row_id_" + s.id));
        if (Settings::get().get_thread_colours()) {
            const hanabi::session_theme::Choice tc =
                hanabi::session_theme::parse(Settings::get().get_session_theme(s.id));
            if (!tc.accent.empty()) {
                const theme::Color bar = theme::accent_color(tc.accent, theme::mode());
                div(ctx, mk(row.ent(), 98),
                    ComponentConfig{}
                        .with_absolute_position()
                        .with_translate(0.0f, 6.0f)
                        .with_size(ComponentSize{pixels(3.0f), pixels(kRowHeight - 12.0f)})
                        .with_custom_background(bar)
                        .with_roundness(0.5f)
                        .with_debug_name("thread_colour_" + s.id));
            }
        }

        bool rowHot = false;
        // Bake the hover wash into the row's BASE fill whenever the pointer is
        // anywhere in the row's subtree, so the fill never flickers as hot moves
        // between the row and its star (see note above).
        {
            rowHot = ctx.mouse_in_subtree(row.ent().id) ||
                     ctx.mouse_was_in_subtree(row.ent().id);
            if (rowHot) {
                if (row.ent().has<afterhours::HasColor>())
                    row.ent()
                        .get<afterhours::HasColor>()
                        .set(theme::hover_over(theme::chrome::sidebar()));
            }
        }

        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        // Defer the open-thread decision: a click on the STAR (a child button)
        // also registers as a click on the row, so opening here would both star
        // AND open the thread (the star appeared "not working" because the
        // thread opened over it). Capture the row-click now, but only actually
        // open below IF the star wasn't the thing clicked this frame.
        bool rowClicked = pointer_click(ctx, row.ent());
        bool starClicked = false;
        // The row announces its children too, for a reader who never
        // reaches the small chevron: "<title>, 3 sub-agents, collapsed".
        {
            const std::size_t kids = childIndex_.count_for(s.id);
            std::string spoken = std::string(display_title_view(s.title));
            if (kids > 0) {
                spoken += ", " + std::to_string(kids) +
                          (kids == 1 ? " sub-agent, " : " sub-agents, ") +
                          (model::children_shown(app.expandedParents, s.id)
                               ? "expanded"
                               : "collapsed");
            }
            hanabi::a11y::set_name(row.ent(), spoken, hanabi::a11y::Role::Row);
        }

        // The glyph slot is the FOLD when the row has children: a chevron
        // that turns to show them beneath, keeping its mark when the thread
        // wants something (the reference's SessionRowView.leadingGlyph:
        // `.fold` for quiet parents, `.foldMark(state)` for the rest). A
        // click on the slot folds; a click anywhere else on the row opens
        // the thread, as ever -- the two are different targets.
        const bool hasChildren = childIndex_.count_for(s.id) > 0;
        const bool wantsAttention =
            mark != SidebarGlyph::Idle && mark != SidebarGlyph::Done;
        const model::RowGlyphRole glyphRole =
            model::row_glyph_role(hasChildren, wantsAttention);
        const bool childrenOpen =
            hasChildren && model::children_shown(app.expandedParents, s.id);
        bool foldClicked = false;
        app.bulkVisibleOrder.push_back(s.id);
        if (app.bulk.selecting) {
            const bool picked = app.bulk.selected.count(s.id) > 0;
            const hanabi::bulk::Outcome* outcome = nullptr;
            if (const auto it = app.bulk.outcomes.find(s.id); it != app.bulk.outcomes.end()) outcome = &it->second;
            const bool troubled = outcome != nullptr && !outcome->leaves_selection();
            const theme::Color ink = troubled ? theme::status_blocked() : picked ? theme::accent() : theme::text_faint();
            auto box = div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([picked, ink](RectangleType rect) {
                        hanabi::glyph::radio(rect, picked, ink, 6.0f);
                    })
                    .with_debug_name((picked ? "row_selected_" : "row_select_") + s.id));
            if (troubled) hanabi::a11y::set_name(box.ent(), hanabi::bulk::row_note(outcome));
        } else if (glyphRole == model::RowGlyphRole::Status) {
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                    .with_transparent_bg()
                    .with_font_size(FontSize::Small)
                    .with_roundness(0.0f)
                    .with_on_draw_fg([mark, rowHot,
                                      failed = s.tag == api::ThreadTag::Failed,
                                      moment = row_moment(s, mark, s.tag == api::ThreadTag::Failed)](RectangleType rect) {
                        draw_mark(rect, mark,
                                  rowHot ? theme::hover_over(theme::chrome::sidebar())
                                         : theme::chrome::sidebar(),
                                  failed, moment);
                    })
                    .with_debug_name("row_glyph"));
        } else {
            const bool marked = glyphRole == model::RowGlyphRole::MarkedFold;
            const theme::Color ink = marked ? mark_color(mark)
                                            : theme::text_secondary();
            // The chevron is PAINT in the glyph slot (10 wide, the
            // reference's measure); the fold's HIT TARGET is the row's
            // leading 28 px, full row height -- a real 28-pt target, not a
            // 13x20 sliver, and the same press-on-the-glyph gesture. A
            // press there folds; a press anywhere else on the row opens.
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_fg([childrenOpen, ink](RectangleType rect) {
                        draw_chevron(rect, /*collapsed=*/!childrenOpen, ink);
                    })
                    // Per parent, like the tab close glyphs: every folded
                    // parent sharing one name made "click the fold" hit
                    // whichever row came first.
                    .with_debug_name((childrenOpen ? "row_fold_open_"
                                                   : "row_fold_") + s.id));
            if (rowClicked && !app.bulk.selecting && row.ent().has<afterhours::ui::UIComponent>()) {
                const RectangleType rr =
                    row.ent().get<afterhours::ui::UIComponent>().rect();
                if (ctx.mouse.pos.x < rr.x + hanabi::viewport::px(kFoldHitW)) {
                    model::toggle_children(app.expandedParents, s.id);
                    ++app.expandedRevision;
                    Settings::get().set_expanded_parents(app.expandedParents);
                    foldClicked = true;
                }
            }
        }

        // Title colour: ONE near-white for every live row. Puffin does not
        // encode attention in a title's brightness — measured, every row in the
        // reference list is (238,238,247) — so the previous
        // secondary/primary/faint split was a hanabi invention that also read
        // as three fonts. Attention still shows in the glyph. Only the
        // deliberately de-emphasized families stay faint.
        theme::Color titleColor = theme::text_primary();
        if (archived) titleColor = theme::text_faint();
        // The row being dragged reads as lifted off the list — faint, the way a
        // semi-transparent row would, so the eye follows the drop line instead.
        if (app.rowDrag.live && app.rowDrag.sessionId == s.id)
            titleColor = theme::text_faint();

        // Title height matches the row's content box (row 32 − top/bottom
        // pad 6 = 20) so the label's own vertical-centering lands the text on
        // the row's true center — otherwise a child shorter than the content
        // box lets fontstash's ascent/descent asymmetry push the glyphs low,
        // and the (full-row) highlight bg looks off-center against the text.
        //
        // Width is in PIXELS, not percent(1.0): afterhours has no flex-grow
        // (afterhours_gaps.md #18), so a percent(1.0f) title in this NoWrap row
        // means 100% of the row and would overflow past its siblings.
        // Columns, in order:
        //   glyph slot   kGlyphW  (leading status indicator — always drawn)
        //   title        (sized in px — takes the remaining width)
        //   count slot   (only on a row that has sub-agents)
        // and, OUT OF FLOW and over the title's tail, the star.
        //
        // NO TIMESTAMP. Puffin's rows carry no time at all, so the column is
        // gone — see the commit message for what that costs the reader.
        //
        // WIDTH MATH / no-overflow (defect: layout-warn spam +
        // solve_violations churn). The columns are fixed-px in a NoWrap row,
        // so if glyph+title+star ever exceeds the row content box the row
        // overflows EVERY frame — afterhours logs a wrap/overflow warning AND
        // runs solve_violations (up to 10 iters) trying to resolve it, a real
        // per-frame drag. This hit hard through the collapse tween (280->52
        // sweeps every intermediate width). So instead of a fixed reserve plus
        // a title floor that can exceed the box, we FIT the columns to the box:
        // keep the title at a sane minimum and DROP the optional trailing
        // columns when they would not fit, rather than overflow.
        //
        // THE STAR IS NOT A COLUMN. It used to be one — 18px reserved on every
        // row whether or not anything was ever drawn in it, so that the row
        // would not reflow when the pointer arrived. That reserve came out of
        // the title, on all twenty rows, forever, to serve an affordance that
        // is invisible at rest; measured against the reference it is the whole
        // of hanabi's title-width deficit, and it truncated three of the
        // reference's twenty titles a word or two early. Puffin reserves
        // nothing here: SessionRowView's trailing items are all conditional
        // and it has no star at all. So the star is now an absolutely
        // positioned child (afterhours skips those in flow), floating over the
        // title's trailing edge on the rows that draw one, and the title gets
        // the full column back. Nothing reflows on hover either — an absolute
        // child cannot move its siblings, which is a stronger guarantee than
        // the reserved slot gave.
        const float kRowPad = kRowLeftInset + kCountRightPad;
        const float kStarW = 18.0f;       // the floating star's own box
        const float kBellW = 18.0f;       // trailing mute slot, left of the star
        const float kTitleMin = 40.0f;    // title floor before dropping columns
        float rowContent = panelW - kRowPad;
        if (rowContent < kGlyphW + 10.0f) rowContent = kGlyphW + 10.0f;
        bool showStar = (rowContent - kGlyphW - kTitleMin) >= kStarW;
        // The mute mark is claimed ONLY by a thread that is actually muted.
        // Reserving it on every row the way the star slot is reserved would tax
        // ~18px off every title in the list for an affordance almost no row
        // uses. Muting is on the row's context menu instead, so nothing appears
        // on hover and no row reflows; a muted row pays for its own mark.
        bool showBell =
            s.muted && (rowContent - kGlyphW - kTitleMin) >= kBellW;
        // The sub-agent count is claimed only by a thread that HAS sub-agents,
        // and it is measured to its own text rather than given a fixed column
        // — the same bargain the mute mark strikes, for the same reason. A
        // fixed slot wide enough for "1/3" would have taken ~20px off every
        // title in the list to serve the third of rows that spawn anything,
        // and a row of ellipsized titles is a worse list than one without
        // counts. A bare "1" costs ~6px, on its own row, and nothing else
        // moves. Checked LAST so it is the first column dropped as the
        // sidebar narrows (the collapse tween sweeps 280 -> 52 and every
        // intermediate width has to fit without overflowing).
        std::string countLabel = ecs::model::sub_agent_label(s);
        bool unreadCount = false;
        if (countLabel.empty()) {
            const int unread = hanabi::read_cursor::unread_count(
                s.last_seq, Settings::get().get_read_seq(s.id));
            if (unread > 0) {
                countLabel = hanabi::read_cursor::unread_label(unread) + " new";
                unreadCount = true;
            }
        }
        float countW = 0.0f;
        if (!countLabel.empty()) {
            countW = std::ceil(theme::text_px(countLabel.c_str(),
                                              count_font_px())) +
                     kAhTextInset;
            if ((rowContent - kGlyphW - kTitleMin -
                 (showBell ? kBellW : 0.0f)) < countW)
                countW = 0.0f;
        }
        bool showCount = countW > 0.0f;
        float reserved = kGlyphW + (showBell ? kBellW : 0.0f) + countW;
        float rowTitleW = rowContent - reserved;
        if (rowTitleW < 16.0f) rowTitleW = 16.0f;  // never zero/negative
        // Ellipsize to the title column's width. At ROW size (12.5px) an avg
        // proportional glyph is ~6.0px; budget at /6.1. The label widget also
        // hard-clips at its pixel width, so a hair-generous char budget just
        // lets the text use the full column instead of ellipsizing early.
        // A thread this client created untitled, while the server may still
        // be naming it, draws the pending label instead of the untitled
        // fallback (kt-jko9; the reference's GeneratedTitleWait).
        const std::string_view rowTitle =
            app.generatedTitleWait.is_pending(
                s.id, s.title,
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count())
                ? std::string_view(api::generated_title_wait::kPendingLabel)
                : display_title_view(s.title);
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(fit_to_width(rowTitle,
                                         theme::type::LIST_ROW,
                                         rowTitleW - kRowTitlePad -
                                             (showCount ? kCountTextPad : 0.0f)))
                .with_size(ComponentSize{pixels(rowTitleW - kRowTitleLead),
                                        pixels(20)})
                .with_margin(Margin{.left = pixels(kRowTitleLead)})
                .with_transparent_bg()
                .with_custom_text_color(titleColor)
                .with_font_size(theme::type::LIST_ROW)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("row_title"));

        // Per-row relative timestamp: a small, faint, right-aligned age
        // ("2h","3d","Jul 28"). Now the RIGHTMOST column (star sits to its
        // left â star/time swapped per Gabe). Fixed-width slot sized in
        // pixels (gap #18). Empty label (unknown/future updated_at) => the slot
        // renders blank but still reserves its width, keeping row layout stable.
        // Star affordance: shown when the row is HOVERED, or always when the
        // thread is already starred (so starred state stays visible at rest).
        // Uses was_hot (previous frame's hot id) since the current frame's hot
        // state isn't resolved until after this render pass. A starred row shows
        // a filled accent star; a hovered-unstarred row shows a faint hollow
        // star to toggle; an unhovered-unstarred row shows nothing.
        // Subtree, not the row entity alone: the star child owns hot while the
        // pointer is on it, and the affordance must not blink out from under
        // the cursor.
        bool rowHovered = ctx.mouse_was_in_subtree(row.ent().id) ||
                          ctx.mouse_in_subtree(row.ent().id) ||
                          // Test-only: force one row's hover (e.g. to capture
                          // the star-on-hover affordance headlessly). No-op
                          // unless HANABI_TEST_HOVER=row:<sessionId>.
                          hanabi::test_hooks::force_hover("row:" + s.id);

        // The muted mark, immediately left of the star, on muted rows only.
        // Clickable, so the one row that shows it also offers the one-click way
        // out; muting in the first place is a row-menu item.
        bool bellClicked = false;
        if (showBell) {
            const std::string mid = s.id;
            auto bell = button(ctx, mk(row.ent(), 5),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(18), pixels(20)})
                    .with_transparent_bg()
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f)
                    .with_on_draw_fg([](RectangleType r) {
                        draw_mute_mark(r, theme::text_secondary());
                    })
                    .with_debug_name("row_muted"));
            if (bell.ent().has<afterhours::HasColor>())
                bell.ent().get<afterhours::HasColor>().skip_hover_override =
                    true;
            if (bell) {
                app.requestToggleMute = mid;
                bellClicked = true;  // suppress the row's open-thread this frame
            }
        }

        // ---- The star, floating over the title's trailing edge -------------
        // Absolutely positioned, so it takes no width from the title and can
        // move nothing when it appears. It lands where the old reserved slot
        // used to sit — immediately left of the count — so the column reads
        // the same as before to anyone who was used to it.
        //
        // It paints its own 18px of row fill before the glyph. A floating
        // affordance over a left-aligned label WILL land on the tail of a long
        // title, and a star sharing pixels with a "g" is unreadable; the chip
        // is the row's own current background, so it reads as the title having
        // made room rather than as a box over it.
        if (showStar && (s.starred || rowHovered)) {
            theme::Color starColor =
                s.starred ? theme::accent() : theme::text_faint();
            const bool rowHot = ctx.mouse_in_subtree(row.ent().id) ||
                                ctx.mouse_was_in_subtree(row.ent().id);
            const theme::Color chip = rowHot
                ? theme::hover_over(theme::chrome::sidebar())
                : theme::chrome::sidebar();
            std::string sid = s.id;
            auto star = button(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(" ")
                    .with_size(ComponentSize{pixels(kStarW), pixels(20)})
                    .with_absolute_position(
                        pixels(panelW - kCountRightPad - countW - kStarW),
                        pixels(6.0f))
                    // No background of its own (and no hover-bg box): the star
                    // is a bare affordance that sits in the row, NOT a boxed
                    // button. transparent lets the row's own fill show through
                    // so only the glyph is visible. skip_hover_override keeps
                    // even that transparent fill from being tinted on hover.
                    .with_transparent_bg()
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_roundness(0.0f)
                    .with_on_draw_fg([starColor, chip,
                                      st = s.starred](RectangleType r) {
                        afterhours::draw_rectangle(
                            RectangleType{r.x, r.y, r.width, r.height}, chip);
                        // Star sits toward the right of its slot but with a
                        // deliberate GAP before the count column to its right
                        // (Gabe: "add padding between the star and time").
                        const float cx = r.x + r.width - 13.0f;
                        const float cy = r.y + r.height * 0.5f - 1.0f;
                        if (!hanabi::icons::draw_at(
                                "star", cx, cy, 12.0f, starColor)) {
                            afterhours::draw_text(st ? "\xe2\x98\x85"
                                                     : "\xe2\x98\x86",
                                                  cx - 6.0f, cy - 6.0f, 12.0f,
                                                  starColor);
                        }
                    })
                    .with_debug_name("row_star"));
            // Keep the star's own fill from ever washing on hover (belt +
            // suspenders with transparent_bg): the row carries the hover wash.
            if (star.ent().has<afterhours::HasColor>())
                star.ent().get<afterhours::HasColor>().skip_hover_override =
                    true;
            if (star) {
                app.requestToggleStar = sid;
                starClicked = true;  // suppress the row's open-thread this frame
            }
        }

        // The sub-agent count: how many threads this one spawned, and how many
        // are still working. RIGHTMOST, in the slot the removed relative-time
        // column used to hold — the reference draws it flush to the row's
        // right edge, and it is data rather than an affordance, so it belongs
        // outside the star the way the timestamp did.
        //
        // A plain div, not a button: the count is a fact about the row, and
        // making it clickable would give the row a second hit target that
        // steals hot from it (the star already costs one).
        if (showCount) {
            const bool live = ecs::model::sub_agents_live(s);
            theme::Color countColor = (live || unreadCount) ? theme::accent() : theme::text_faint();
            if (archived) countColor = theme::text_faint();
            div(ctx, mk(row.ent(), 6),
                ComponentConfig{}
                    .with_label(countLabel)
                    .with_size(ComponentSize{pixels(countW), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(countColor)
                    .with_font_size(count_font_px())
                    // LEFT, not Right — see kAhTextInset. The slot is sized to
                    // the text plus that inset, so left-aligning puts the
                    // digits flush against the slot's (and the row's) right
                    // edge, which is what right-aligning could not do.
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(unreadCount ? "row_unread_count" : "row_subagent_count"));
        }

        // Right-click opens the row's context menu at the cursor. Always
        // offered now: Archive is machine-local, so the menu has an item to
        // show even against a backend with no rename verb.
        // offered now: Mute is machine-local, so the menu has an item to show
        // even against a backend with no rename verb.
        if (right_pressed_in(ctx, app, row.ent())) {
            app.rowMenuOpen = true;
            app.rowMenuSessionId = s.id;
            app.rowMenuX = ctx.mouse.pos.x;
            app.rowMenuY = ctx.mouse.pos.y;
        }

        // Apply the deferred row-open: open the thread on a row click UNLESS the
        // star was what got clicked (starring must not also open the thread).
        if (rowClicked && !starClicked && !bellClicked && !foldClicked) {
            const bool modified = hanabi::keys::cmd_or_ctrl_down() || hanabi::keys::shift_down();
            if (app.bulk.selecting || modified) {
                auto& b = app.bulk;
                const bool starting = !b.selecting;
                if (starting) b.selecting = true;
                const auto g = hanabi::bulk::gesture(hanabi::keys::shift_down());
                const hanabi::bulk::Applied next = hanabi::bulk::apply(
                    g, s.id, starting ? hanabi::bulk::Selected{} : b.selected,
                    starting ? b.lastOpened : b.anchor,
                    g == hanabi::bulk::Gesture::Extend ? app.bulkVisibleOrderShown : std::vector<std::string>{});
                b.selected = next.selected;
                b.anchor = next.anchor;
            } else {
                app.bulk.lastOpened = s.id;
                app.requestOpenTab = s.id;
            }
        }
        if (std::getenv("HANABI_DUMP") && (rowClicked || ctx.mouse.just_released) &&
            ctx.mouse_was_in_subtree(row.ent().id))
            std::fprintf(stderr,
                         "row click: %s rowClicked=%d star=%d bell=%d fold=%d down=%d hot=%d "
                         "active=%d focus=%lld\n",
                         s.id.c_str(), rowClicked ? 1 : 0, starClicked ? 1 : 0, bellClicked ? 1 : 0,
                         foldClicked ? 1 : 0,
                         row.ent().get<afterhours::ui::HasClickListener>().down ? 1 : 0,
                         ctx.is_hot(row.ent().id) ? 1 : 0, ctx.is_active(row.ent().id) ? 1 : 0,
                         static_cast<long long>(ctx.focus_id));
        return row.ent().id;
    }

    // The indent of a child row under its parent: the parent's glyph slot
    // plus the gap, so the child's own glyph lines up under the parent's
    // title.
    static constexpr float kChildIndent = kGlyphW + 6.0f;
    // The leading strip of a parent row that folds instead of opening.
    static constexpr float kFoldHitW = 28.0f;
};

}  // namespace ecs
